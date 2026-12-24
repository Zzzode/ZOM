# RFC 0046 Review And Implementation Tracker

## Discussion Record

RFC 0046 defines the concrete abort-mode panic contract for the forced error
operators `expr!!` and `expr as! T`: the `ZomPanicInfo` C11 carrier and
`PanicInfoView` mapping, the deterministic single-line stderr record, the
process-wide single-writer discipline, the exit code, and the no-cleanup
guarantee. The 2026-08-24 draft predates every backend/runtime panic
implementation and states that nothing is implemented. This tracker records
the baseline-alignment revision of the proposal on top of `c42257e1` (the
merged PR #106 head, 2026-12-24), which includes the G4.2 work and its Built
MIR dump-tool fix from RFC 0069, now `ACCEPTED`, plus the Round 1 and Round 2
review records.

### Baseline alignment revision (2026-12-24)

The RFC text was revised in place to replace stale draft premises with facts
read directly from the `c42257e1` tree. The revision records the following
changes relative to the 2026-08-24 draft:

- BA46-1: Removed the draft's "nothing here is implemented yet" premise from
  Summary, Motivation, Guide-Level Explanation, Reference-Level Design, and
  Compatibility And Rollout. The RFC distinguishes the baseline interim abort
  shim from the target contract:
  `runtime/panic.h:27-58` already defines `ZomPanicKind` as `uint8_t` with
  values `0..7`, `ZomSourceSpan`, `ZomPanicInfo`, and the two noreturn
  declarations; `runtime/panic.c:28-94` renders the legacy
  `panic(kind=...)` line with repeated writes and calls `abort()` after
  `ZOM_FLUSH_HOST_COVERAGE()`, yielding `SIGABRT`;
  `compiler/lir/lir-panic-lowering.cc:23,96-152` lowers only `!!`, fills only
  kind/file/line/column/byte fields, and leaves `message`, `payload`,
  `backtrace`, and `taskId` zeroed. For `as!`, `CastMode::ForcedChecked` exists
  only in the schema/codec (`compiler/checker/inference/checked-facts.h:306`,
  `checked-facts-codec.cc:935`) and has zero checker producers:
  `compiler/checker/body/body-expressions.cc:703-704,773-775,801-803` all write
  `Guaranteed`, validation requires `Guaranteed` at
  `compiler/checker/inference/checked-facts-validation.cc:510,1247`, and the
  integer `as_force_pos_56.zom` fixture is `Guaranteed`/`IntegerNarrowChecked`
  while pointer/float `as!` are rejected
  (`body-expressions.cc:671,739-741`); HIR keeps only `Guaranteed`
  (`compiler/hir/build/recursive-hir-expressions.cc:111-114`), Built MIR has
  only `ForcedUnwrapPanic` (`compiler/mir/built-mir.h:630-637`), and LIR
  dispatches only that kind (`compiler/lir/lir-drop-lowerer.cc:696-697`).
- BA46-2: Froze `ZomPanicKind` discriminants: existing `0..7` stay unchanged
  and `ZOM_PANIC_FORCED_CAST = 8` is appended after `ZOM_PANIC_RUNTIME = 7`.
  The RFC pins synchronization across `runtime/panic.h`,
  `compiler/lir/lir-panic-lowering.cc`
  (`kForcedUnwrapPanicKind = 0` at `:23`; `kForcedCastPanicKind = 8` added in
  G3.1; consumed by G3.2 lowering), and
  `tests/unittests/runtime/panic-test.cc` (`sizeof` and value/name assertions).
- BA46-3: Fixed the C11 `ZomPanicInfo` layout and the exact `PanicInfoView`
  mapping including `span.file`, `span.line`, `span.column`,
  `span.byteStart`, `span.byteEnd`, `message`, `payload`, `backtrace`, and
  `taskId`. Added the defensive fallbacks: null `info` substitutes
  `ZOM_PANIC_RUNTIME` with zeroed metadata, `kind > 8` clamps to
  `ZOM_PANIC_RUNTIME` (`runtime/panic.c:60,67-68` baseline rule), null file
  renders `<unknown>`, and absent detail renders `<panic payload unavailable>`.
  The `payload` field is fixed as a borrowed residual debug-summary view for
  `!!` and `NULL` for `as!`; `backtrace` is `NULL`/unrendered under abort-first;
  `taskId` stays in the struct but is not printed in the line.
- BA46-4: Fixed the stderr renderer and concurrency contract: single line
  `zom: panic: <kind>: <file>:<line>:<column>: <detail>\n`, fixed tokens for all
  nine kinds plus the other-kind compatibility policy (legacy underscore tokens
  replaced one-shot; out-of-range and null fall back to `runtime`), output-side
  hard budgeting inside a fixed 8,192-byte stack buffer with no heap allocation,
  no libc stdio, and no independent TLS state, UTF-8 scalar-boundary truncation
  with CR/LF escaping, a process-wide static atomic spin lock in the style of
  `runtime/task/task-linux.c:99-112` (compatible with shared creator TLS in
  raw-clone tasks per `runtime/task/task-linux.c:96-98,192-193`), and a single
  atomic write-class call under the lock with `EINTR`/partial retry. The lock
  and renderer are explicitly non-reentrant and not async-signal-safe.
- BA46-5: Fixed process termination: exit code `101`; on Linux, one unified
  implementation for main thread and raw-clone tasks uses the direct bare
  syscall `exit_group(101)` via `zomExitGroup(101)`
  (`runtime/syscall/syscall.h:93-95`) and direct syscall `write(2)` for stderr,
  never libc `write`/`_Exit`/`exit` or thread-only `SYS_exit`; non-Linux POSIX
  uses `_Exit(101)` and Windows `_exit(101)`; never `__zom_runtime_exit`
  because `runtime/process.c:10-15` calls `exit()` and would run `atexit` hooks
  and flush user stdio; flush `ZOM_FLUSH_HOST_COVERAGE()` only under
  `ZOM_RUNTIME_HOST_COVERAGE_TEST` on the non-raw-clone hosted path (skipped
  when `zomTaskCurrentThreadIsRaw()` is true on Linux), and obey RFC 0060's
  whole-process termination rule (`docs/rfc/0060-concurrent-task-spawn-runtime.md:380-413`;
  `runtime/task/task-linux.c:75-84` uses `zomExitGroup` for status `70`).
- BA46-6: Added the G4/G3 boundary against RFC 0069 (status `ACCEPTED`):
  abort-mode entry runs no user destructor, drop glue, or vtable drop thunk;
  future G3 unwind landing pads reuse RFC 0069's G4 structured drop glue and
  vtable drop thunks under the authoritative whole-aggregate `deinit` proof
  without defining a second cleanup semantics.
- BA46-7: Reworked Compatibility And Rollout to list every baseline consumer
  that must migrate in the same G3.1 change:
  `tests/unittests/runtime/panic-test.cc`,
  `tests/unittests/runtime/alloc-test.cc`,
  `tests/unittests/runtime/runtime-c-abi.c`,
  `tests/tools/check-error-panic.py`,
  `tests/tools/check-native-run.py`,
  `tests/integration/error-panic/src/main.zom`,
  `tests/integration/error-panic/Zom.toml`, the
  `error-panic`/`--panic-case` wiring in `tests/CMakeLists.txt`, and the new
  Linux raw-clone panic isolation case in
  `tests/unittests/runtime/task-runtime-integration.cc`
  (`task-runtime-integration`); it also notes the existing LIR/LLVM
  declaration tests that remain valid and the design notes that must be
  updated. It fixes the pre-1.0 one-shot switch and per-slice rollback, with no
  dual format or signal fallback.
- BA46-8: Replaced obsolete Repository Impact paths (removed
  `compiler/ir/**`) with real baseline paths in HIR, MIR, LIR, LLVM, target,
  CLI, runtime, raw syscall, raw-task, design, and test areas. Added the
  `concurrency` owner for `runtime/task/**` so the Repository Impact owner
  column (`rfc`, `error-system`, `ir-backend`, `runtime-memory`, `concurrency`,
  `spec-audit`, `verification`) exactly matches frontmatter `required-owners`,
  and every owner exists in `.codex/subagents/manifest.yaml`. `compiler/checker/**`
  is deliberately absent because RFC 0005 owns the checker prerequisite and
  this RFC consumes its facts read-only.
- BA46-9: Split Implementation Plan and Test Plan into G3.1 (target abort
  renderer, kind append, exit `101`, output-budget expansion tests, Linux
  raw-clone panic test, and existing test/fixture migration) and G3.2 (`as!`
  `ForcedCast` HIR/MIR/LIR lowering after its RFC 0005 prerequisite and
  end-to-end native verification), using the actual CMake presets (`sanitizer`,
  `llvm`, `coverage`), CTest labels (`unittest`, `lit`, `llvm`), the existing
  `error-panic`, `native-run-cli`, `panic-test`, `alloc-test`, and
  `task-runtime-integration` lanes, and `scripts/run-repo-lint.sh`.
- BA46-10: Resolved the draft's two Open Questions: the forced-cast detail uses
  only the canonical static RFC 0005 type display (`cast <source> as! <target>`)
  with no runtime kind name, and `taskId` stays in `ZomPanicInfo` without being
  printed in the fixed line. Open Questions is now `None`.
- BA46-11: Moved status from `DRAFT` to `REVIEW` with `updated: 2026-12-24`,
  `approvers: []`, `discussion` and `tracking-issue` pointing to this tracker,
  `decision: TBD`, `implementation: TBD`; retained the 2026-08-24 DRAFT row and
  appended the 2026-12-24 REVIEW row; updated only the RFC 0046 row in
  `docs/rfc/README.md`.

The baseline revision changed only
`docs/rfc/0046-forced-error-operator-panic-abort-abi.md`,
`docs/rfc/README.md`, and this tracker. No source code, test, script, or
related RFC was modified, and no target behavior is claimed implemented.

### Round 1 independent review returned changes (2026-12-24)

An independent read-only 7-owner review of frozen commit
`33df66a08edfa7165c3cb6ef9f8b86d54c89c45c` returned REWORK: `rfc` APPROVE and
the remaining six owners REQUEST-CHANGES (0 BLOCKER / 3 MAJOR / 2 MINOR):

- `rfc`: APPROVE.
- `error-system`: REQUEST-CHANGES due to M46-3.
- `ir-backend`: REQUEST-CHANGES due to M46-3.
- `runtime-memory`: REQUEST-CHANGES due to M46-1 and M46-2.
- `concurrency`: REQUEST-CHANGES due to M46-2.
- `spec-audit`: REQUEST-CHANGES due to M46-3, m46-1, and m46-2.
- `verification`: REQUEST-CHANGES due to M46-1 and M46-2.

Findings:

- M46-1 (MAJOR, `runtime-memory`/`verification`): the frozen RFC combined an
  8,192-byte stack buffer, 1,024-byte `file` input, 4,096-byte detail input,
  and CR/LF `1->2` escaping without accounting for escape expansion; 4,096
  all-CRLF bytes expand to 8,192 bytes and with the path reach 9,279-10,303
  bytes. The RFC must use an output-side hard budget with streaming
  escape/truncation and add expansion-boundary tests.
- M46-2 (MAJOR, `runtime-memory`/`concurrency`/`verification`): the RFC did not
  pin the Linux raw-clone mechanism under shared creator TLS and no
  `CLONE_SETTLS`: G3.1 unconditionally called libc `_Exit(101)`, raw-clone
  termination was only vaguely described, `write`/coverage-flush libc TLS/errno
  constraints were unstated, the spin lock's non-reentrant/non-signal-safe
  boundary was unstated, and no raw-clone panic exit-`101` test existed.
- M46-3 (MAJOR, `error-system`/`ir-backend`/`spec-audit`): the frozen RFC and
  tracker claimed the checker recorded `CastMode::ForcedChecked`; in fact the
  mode has zero producers, all three `CheckedCastFact` sites write `Guaranteed`,
  and `checked-facts-validation.cc:510,1247` admit only `Guaranteed`
  (integer `as!` is `Guaranteed/IntegerNarrowChecked`; pointer/float `as!` are
  rejected). The baseline must be corrected, G3.2 must state its RFC 0005
  prerequisite and validator admission dependency, and Repository Impact must
  not misattribute `compiler/checker/**` to `error-system`.
- m46-1 (MINOR, `spec-audit`): `PackagePanicStrategy` is defined at
  `compiler/target/registered-target-selection.h:29`;
  `compiler/target/target-registry.h:31` defines `BackendPanicStrategy`.
- m46-2 (MINOR, `spec-audit`): Guide-Level wrongly cited Chapter 11 for `as!`;
  Chapter 11 specifies only `?!` and `!!`, while `as!` is specified in
  `docs/spec/chapters/03-types.md` and `docs/spec/chapters/04-expressions.md`.

### Round 2 revision (2026-12-24)

The RFC and tracker were revised in place on top of frozen commit
`33df66a08edfa7165c3cb6ef9f8b86d54c89c45c` to close all five findings in one
change; no source, test, script, or other RFC file was modified:

- M46-1: Replaced input-size budgeting with an output-side hard budget in
  Abort Message Layout And Rendering Rules. Inside the fixed 8,192-byte stack
  buffer, one byte is reserved for `\n`; the fixed skeleton (prefix, kind,
  coordinates, separators, detail prefix, reserved newline) is at most 64
  output bytes and is never truncated; `<file>` is streamed/escaped into at
  most 1,024 output bytes; after coordinates and detail prefix, detail output
  budget is the remaining capacity minus the reserved newline byte; detail
  input scans at most 4,096 bytes; every UTF-8 scalar is appended only if its
  escaped output length (`CR`/`LF` `1->2`) fits, so truncation stops at a
  UTF-8 scalar/escape boundary. The worst case is exactly 64 + 1,024 + 7,104
  = 8,192 total bytes. Acceptance Criteria, G3.1 step 6, and Test Plan now
  require a 4,096-byte all-CR/all-CRLF/all-LF/multi-byte residual combined
  with a 1,024-byte all-CRLF/all-CR path to stay at or below 8,192 bytes, keep
  valid UTF-8, never split an escape or scalar, and end with one newline.
- M46-2: Pinned the Linux mechanism in Reference-Level Design, G3.1 steps 3-4,
  Security And Safety Impact, Acceptance Criteria, and Test Plan. Linux uses
  one unified implementation for main-thread and raw-clone callers: stderr is
  written by direct raw syscall `zomSyscall3(ZOM_SYS_WRITE, 2, ...)` with
  `-ZOM_EINTR`/partial retry, and termination is direct bare
  `zomExitGroup(101)` (`runtime/syscall/syscall.h:93-95`); libc `write`,
  `_Exit`, `exit`, and thread-only `SYS_exit` are forbidden on the Linux panic
  path, while non-Linux POSIX uses `write` + `_Exit(101)` and Windows
  `_write(2, ...)` + `_exit(101)`. `ZOM_FLUSH_HOST_COVERAGE()` runs only under
  `ZOM_RUNTIME_HOST_COVERAGE_TEST` on the non-raw-clone hosted path, gated by
  `zomTaskCurrentThreadIsRaw()` on Linux. The renderer and spin lock are
  explicitly non-reentrant and not async-signal-safe; same-thread reentry and
  signal-handler/fault-context calls are prohibited, and the lock holder
  immediately ends the whole process. G3.1/Test Plan add the isolated Linux
  raw-clone panic test in `tests/unittests/runtime/task-runtime-integration.cc`
  (`task-runtime-integration`, enabled with
  `ZOM_ENABLE_PRIVILEGED_LINUX_SANDBOX_TESTS=ON`) asserting whole-process exit
  `101`, canonical stderr line, and join result slot not read. Repository
  Impact adds `runtime/syscall/syscall.h` (`runtime-memory`) and
  `tests/unittests/runtime/task-runtime-integration.cc` (`verification`).
- M46-3: Corrected every baseline statement in the RFC and tracker:
  `CastMode::ForcedChecked` exists only in schema/codec
  (`checked-facts.h:306`, `checked-facts-codec.cc:935`), has zero checker
  producers, all three `CheckedCastFact` sites write `Guaranteed`
  (`body-expressions.cc:703-704,773-775,801-803`), validation admits only
  `Guaranteed` (`checked-facts-validation.cc:510,1247`), integer `as!` is
  `Guaranteed`/`IntegerNarrowChecked`, and pointer/float `as!` are rejected
  (`body-expressions.cc:671,739-741`). Added the RFC 0005 Prerequisite For
  G3.2 section and G3.2 step 1: G3.2 depends on RFC 0005 (`binder-checker`)
  delivering `ForcedChecked` production plus validator admission; this RFC
  does not modify `compiler/checker/**`. Repository Impact contains no
  `compiler/checker/**` path and states the read-only prerequisite explicitly.
- m46-1: Corrected Reference-Level Design to state that
  `PackagePanicStrategy` is defined at
  `compiler/target/registered-target-selection.h:29`, `BackendPanicStrategy`
  at `compiler/target/target-registry.h:31`, and
  `compiler/target/target-registry.cc:445-460` verifies package/backend
  strategy alignment.
- m46-2: Corrected Guide-Level and Documentation And Teaching Plan to cite
  `docs/spec/chapters/11-error-handling.md` only for `?!`/`!!`, and
  `docs/spec/chapters/03-types.md` plus `docs/spec/chapters/04-expressions.md`
  for `as!`.
- Bookkeeping: appended the specified Round 2 Status History row to RFC 0046,
  added Round 1 verdicts and a `Round 2 verdict` column (all seven owners
  `PENDING`) to the Review Tracker, and refreshed the Proposal SHA-256 below
  from the final RFC bytes.

### Round 2 independent review returned changes (2026-12-24)

An independent read-only 7-owner review of frozen commit
`cfb3b1cef1ba2de847c16f5e3f2869b6527991e1` returned 6/7 APPROVE and confirmed
Round 1 findings M46-1, M46-2, M46-3, m46-1, and m46-2 closed (0 BLOCKER / 0
MAJOR):

- `rfc`: APPROVE.
- `error-system`: APPROVE.
- `runtime-memory`: APPROVE.
- `concurrency`: APPROVE.
- `spec-audit`: APPROVE.
- `verification`: APPROVE.
- `ir-backend`: REQUEST-CHANGES due only to m46-3.
- m46-3 (MINOR, `ir-backend`): the `kForcedCastPanicKind = 8` slice
  attribution was self-contradictory. The RFC line at `:371` and tracker
  BA46-2 at `:43-44` said the constant was "added by G3.2", while G3.1 step 2,
  Compatibility And Rollout, Acceptance Criteria, and the Implementation
  Tracker all said G3.1 adds it and G3.2 consumes it. The RFC and tracker must
  align that attribution to G3.1 addition and G3.2 consumption.

### Round 3 revision (2026-12-24)

The RFC and tracker were revised in place on top of frozen commit
`cfb3b1cef1ba2de847c16f5e3f2869b6527991e1`; no other approved clause was
changed:

- m46-3: Changed RFC `:371` and tracker BA46-2 to state that
  `kForcedCastPanicKind = 8` is "added in G3.1; consumed by G3.2 lowering",
  matching G3.1 step 2, Compatibility And Rollout, Acceptance Criteria, and
  the Implementation Tracker. A global `grep kForcedCastPanicKind` confirms
  there are no remaining conflicting attribution statements.
- Bookkeeping: appended the specified Round 3 Status History row to RFC 0046,
  recorded the Round 2 independent review verdicts and added a `Round 3
  verdict` column (all seven owners `PENDING`) to the Review Tracker, and
  refreshed the Proposal SHA-256 below from the final RFC bytes.

### Round 3 independent review approved (2026-12-24)

On 2026-12-24 the Round 3 independent read-only final review of frozen commit
`43c3b40177183063847d78b5174f14f64cabc7f7` returned APPROVE from all seven
required owners (`rfc`, `error-system`, `ir-backend`, `runtime-memory`,
`concurrency`, `spec-audit`, `verification`) with 0 BLOCKER / 0 MAJOR /
0 MINOR and no new findings. The review confirmed `m46-3` closed and verified
that the frozen draft preserves the existing `ZomPanicKind` `0..7` plus
`ZOM_PANIC_FORCED_CAST = 8`, the 8,192-byte output-side budget, the Linux
raw-clone direct syscall `write(2)` and `zomExitGroup(101)` termination and
coverage gates, the `ForcedChecked` zero-producer baseline and RFC 0005
prerequisite, the cited paths and owners, and the G3.1 addition / G3.2
consumption attribution of `kForcedCastPanicKind = 8`. Combined with that
approval, the owner approved accepting RFC 0046 on 2026-12-24. RFC 0046
advanced from `REVIEW` to `ACCEPTED` with `approvers` covering all seven
required owners and `decision` pointing to this tracker's Decision Record;
`implementation` remains `TBD` because G3.1 and G3.2 are not implemented by
this documentation change.

| Proposal SHA-256 | `2cb7a8e47984a142b609bb3588fd6bd4c3831d7c83276a77a79d880be111b4aa` |
|---|---|

## Review Tracker

Status: ACCEPTED (2026-12-24). Round 1 independent review of frozen
`33df66a08edfa7165c3cb6ef9f8b86d54c89c45c` returned `rfc` APPROVE and
`error-system`, `ir-backend`, `runtime-memory`, `concurrency`, `spec-audit`, and
`verification` REQUEST-CHANGES (0 BLOCKER / 3 MAJOR / 2 MINOR: M46-1, M46-2,
M46-3, m46-1, m46-2). The Round 2 revision addressed all five findings, and the
Round 2 independent review of frozen `cfb3b1cef1ba2de847c16f5e3f2869b6527991e1`
returned 6/7 APPROVE with only `ir-backend` REQUEST-CHANGES on m46-3 (0
BLOCKER / 0 MAJOR). The Round 3 revision aligns that attribution, and the
Round 3 independent read-only final review of frozen
`43c3b40177183063847d78b5174f14f64cabc7f7` returned 7/7 APPROVE (0 BLOCKER /
0 MAJOR / 0 MINOR), closing m46-3 with no new findings; RFC 0046 advanced to
`ACCEPTED` on 2026-12-24.

| Owner | Round 1 verdict | Round 2 verdict | Round 3 verdict | Evidence / notes |
|---|---|---|---|---|
| rfc | APPROVE | APPROVE | APPROVE | Round 1 approved governance shape, frontmatter links, status transition, tracker snapshot, and RFC index synchronization for `c42257e1`; Round 2 approved the revised RFC/tracker; Round 3 independent review of frozen `43c3b401` returned APPROVE, confirming the status metadata, tracker snapshot, and RFC index synchronization. |
| error-system | REQUEST-CHANGES (M46-3) | APPROVE | APPROVE | Round 1 returned M46-3; Round 2 corrected the `ForcedChecked` baseline and added the RFC 0005 prerequisite, keeping Chapter 11 limited to `?!`/`!!` and `as!` references in Chapters 03/04; Round 2 approved; Round 3 independent review of frozen `43c3b401` returned APPROVE, confirming the `ForcedChecked` zero-producer baseline, RFC 0005 prerequisite, and Chapter citations. |
| ir-backend | REQUEST-CHANGES (M46-3) | REQUEST-CHANGES (m46-3 only) | APPROVE | Round 1 returned M46-3; Round 2 corrected baseline lowering facts, gated G3.2 on RFC 0005 `ForcedChecked` production/validation, and fixed target strategy header citations; Round 2 returned only the `kForcedCastPanicKind = 8` attribution contradiction (m46-3), which Round 3 aligned to G3.1 addition and G3.2 consumption; Round 3 independent review of frozen `43c3b401` returned APPROVE, confirming the attribution is consistent across the RFC and tracker. |
| runtime-memory | REQUEST-CHANGES (M46-1, M46-2) | APPROVE | APPROVE | Round 1 returned M46-1/M46-2; Round 2 adopted the output-side hard budget and pinned Linux direct syscall `write(2)` + `zomExitGroup(101)`, non-raw coverage flush, non-reentrant/non-signal-safe boundary, and tests; Round 2 approved; Round 3 independent review of frozen `43c3b401` returned APPROVE, confirming the budget, Linux syscall termination, and coverage-flush boundary. |
| concurrency | REQUEST-CHANGES (M46-2) | APPROVE | APPROVE | Round 1 returned M46-2; Round 2 pinned raw-clone unified `zomExitGroup(101)` termination, raw syscall I/O, coverage-flush exclusion, and the `task-runtime-integration` whole-process exit-`101` test; Round 2 approved; Round 3 independent review of frozen `43c3b401` returned APPROVE, confirming the raw-clone unified termination, non-reentrant/non-signal-safe boundary, and raw-clone panic test coverage. |
| spec-audit | REQUEST-CHANGES (M46-3, m46-1, m46-2) | APPROVE | APPROVE | Round 1 returned M46-3, m46-1, m46-2; Round 2 corrected `PackagePanicStrategy`/`BackendPanicStrategy` header citations, moved `as!` spec references to Chapters 03/04, and corrected baseline facts; Round 2 approved; Round 3 independent review of frozen `43c3b401` returned APPROVE, confirming path and owner attribution, strategy header citations, and `as!` spec references. |
| verification | REQUEST-CHANGES (M46-1, M46-2) | APPROVE | APPROVE | Round 1 returned M46-1/M46-2; Round 2 added expansion-boundary tests, raw-clone panic isolation test, updated Test Plan commands, and updated `tests/unittests/runtime/task-runtime-integration.cc` impact; Round 2 approved; Round 3 independent review of frozen `43c3b401` returned APPROVE, confirming the expanded test plan, output-boundary and raw-clone tests, and repository gate evidence requirements. |

## Decision Record

Accepted on 2026-12-24. The Round 3 independent read-only final review of
frozen commit `43c3b40177183063847d78b5174f14f64cabc7f7` returned APPROVE from
all seven required owners (`rfc`, `error-system`, `ir-backend`,
`runtime-memory`, `concurrency`, `spec-audit`, `verification`), closing
`m46-3` with 0 BLOCKER / 0 MAJOR / 0 MINOR and no new findings. Owner decision:
the owner approved accepting RFC 0046 after the 7/7 independent Round 3 review
on 2026-12-24. RFC 0046 advanced from `REVIEW` to `ACCEPTED` with `approvers`
covering all seven required owners and `decision` pointing to this record. This
decision advances only the document status to `ACCEPTED`; it does not include
or claim implementation of G3.1 or G3.2, and `implementation` remains `TBD`.
Every normative clause from `## Summary` through `## Open Questions` remains
byte-identical to `43c3b40177183063847d78b5174f14f64cabc7f7`.

## Implementation Tracker

- Baseline at `c42257e1` (merged PR #106 head) already carries the interim
  abort shim: `runtime/panic.h` defines the `uint8_t` kind enum `0..7`,
  `ZomSourceSpan`, `ZomPanicInfo`, and noreturn `__zom_panic`/
  `__zom_abort_panic`; `runtime/panic.c` writes the legacy `panic(kind=...)`
  record with repeated writes, flushes coverage, and calls `abort()`;
  `compiler/lir/lir-panic-lowering.cc` lowers only `!!` and zero-initializes
  `message`, `payload`, `backtrace`, and `taskId`; `compiler/lir/verify/lir-verifier.cc`
  pins the `void(ptr)` declaration; `compiler/backend/llvm/llvm-c-abi.cc` adds
  `NoReturn`; `tools/zomc/zomc-host-target.cc` registers only abort specs and
  `tools/zomc/zomc-emit.cc` rejects unwind with `panic-unwind-unsupported`.
  At this baseline `CastMode::ForcedChecked` has no checker producer and
  validation admits only `Guaranteed`; `as!` has no lowering.
- G3.1 (planned, not implemented): append `ZOM_PANIC_FORCED_CAST = 8` and
  synchronize `kForcedCastPanicKind = 8`; replace `runtime/panic.c` with the
  target output-side-budget single-line renderer, process-wide atomic spin
  lock, Linux direct syscall `write(2)` and `zomExitGroup(101)` for main and
  raw-clone tasks, non-Linux `write`/`_write` + `_Exit(101)`/`_exit(101)`,
  non-raw-clone-only coverage flush, and the documented non-reentrant /
  non-signal-safe boundary; migrate
  `tests/unittests/runtime/panic-test.cc`,
  `tests/unittests/runtime/alloc-test.cc`,
  `tests/unittests/runtime/runtime-c-abi.c`,
  `tests/tools/check-error-panic.py`,
  `tests/tools/check-native-run.py`, the `error-panic` fixture/comment and
  `tests/CMakeLists.txt` expectations; add output-side expansion-boundary
  tests and the Linux raw-clone panic isolation test in
  `tests/unittests/runtime/task-runtime-integration.cc`
  (`task-runtime-integration`).
- G3.2 (planned, not implemented): prerequisite owner `binder-checker`
  (RFC 0005) delivers `CastMode::ForcedChecked` production and validator
  admission at `checked-facts-validation.cc:510,1247`; then HIR accepts
  `ForcedChecked`, Built MIR adds the distinct forced-cast panic terminator,
  LIR lowers it to `ZomPanicInfo` kind `8` with canonical
  `"<source-type> as! <target-type>"` message and null payload/backtrace, and
  verifier/LLVM plus end-to-end native verification cover forced unwrap and
  forced cast through the existing LLVM and native lanes.
- Deferred follow-up: the lowering-side borrowed residual debug-summary
  producer for `!!` is not part of G3.1; until it lands, `!!` passes
  `payload = NULL` and the target output deterministically uses the RFC 0006
  fallback `residual = <panic payload unavailable>`.
- This Round 3 review revision changes only `docs/rfc/**`; no source code,
  test, script, or implementation contract is modified. The target contract
  remains a reviewable proposal until G3.1 and G3.2 land with evidence.
- The acceptance change on 2026-12-24 updates only `docs/rfc/**` (this RFC's
  frontmatter and Status History, this tracker, and the RFC index); every RFC
  0046 line from `## Summary` through `## Open Questions` remains byte-identical
  to frozen Round 3 commit `43c3b40177183063847d78b5174f14f64cabc7f7`, and no
  source code or implementation contract is modified. G3.1 and G3.2 remain
  planned and unimplemented.
