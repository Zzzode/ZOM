# RFC 0060 Review And Implementation Tracker

## Discussion Record

RFC 0060 is the freestanding physical-task runtime: `spawn` produces a `Linear`
`Task<T>` joined once, built on raw Linux clone/futex with the
`CLONE_CHILD_CLEARTID` join protocol, an assembly trampoline for a 16-aligned
stack, and the new LIR `ExternCall` terminator carrying `__zom_` symbols. It is
the runtime base that the already-ACCEPTED RFCs 0062-0065 build on; the review
here must confirm its contracts are consistent with the decisions those RFCs
made (notably: only the ExternCall terminator comes from 0060; the generic futex
parking entries and allocator are defined in 0063).

Current-state facts verified during authoring: `runtime/` holds only entry asm,
panic, and drop; the zc pthread/mutex host library cannot be linked into a
freestanding program; the LIR `TerminatorKind` next free tag is `0x0c` with no
ExternCall today; `zomc run` required runtime symbols are currently empty.

## Review Tracker

Status: REVIEW. One agent review per required owner; a genuine APPROVE is
recorded only after the owner's review returns it.

| Owner | Surface reviewed | Verdict | Date | Evidence / findings |
|---|---|---|---|---|
| concurrency | clone/CLEARTID join, futex, trampoline protocol | APPROVE | 2026-11-15 (re-review) | Round 1 REQUEST-CHANGES (B1 + M1-M4). Re-review independently re-derived the musl pre-push/pop/call arithmetic (B-24 entry rsp%16==8; pop r12/rax/rdi reaches 0; direct call enters thunk at 8) and verified rdi handoff, TCB/r12 callee-saved flow, single-mmap lifecycle, all six seccomp-posture references consistent (policy at linux-sandbox-policy.cc:164 lacks 56/202, default trap at :218), panic/exit semantics, and every NIT fixed against real source. CLEARTID backbone re-confirmed sound, no UAF/double-free; syscall numbers 56/202/60/231/1 and all IR tags verified. New non-blocking NIT: Summary/Goals syscall list omitted munmap and SYS_exit - FIXED in the same pass. No new BLOCKER/MAJOR. |
| ir-backend | ExternCall terminator, LLVM extern path, verifier | APPROVE | 2026-11-15 (round 3) | Round-1 BLOCKER + 3 MAJOR fixed in round 2; round 2 found one blocking MAJOR (ExternCall arity vs fixed two-param ABI) plus NITs. Round 3 APPROVE: zero-arg spawn now always passes two ExternCall args (thunk + zero i64 constant matching the pre-push zero word), join one arg, both within kMaxCallArguments=3, consistent across the ABI table, pre-push, HIR-vs-LIR layering, and fail-close matrix; single-symbol FunctionType conflict removed. All NITs fixed and repo-verified: 11 ownership components (9 facts + 2 overlays) confirmed to dispatch MirTerminatorKind with flow fail-closed at flow.cc:392; checker UnsafeOperation::ExternCall name clash noted (checked-facts.h:619); Mermaid labels aligned to HirTaskSpawnExpression/HirTaskJoinExpression. Tags 0x0c/0x13/0x0a/MIR 0x08-0x09 re-verified true next-free; ASCII clean; no new contradiction. |
| binder-checker | Task<i64> Linear marker, spawn admission facts | APPROVE | 2026-11-15 (re-review) | Round 1 REQUEST-CHANGES (2 MAJOR). Re-review verified against source: markerImplRest (g4:822-828) has no generics, ZOM2101 at diagnostics-parse.def:120 emitted declaration-parser.cc:2480, concrete negative impl parses (marker_impl_short_neg_pos_16) and signature-facts.cc:9941 records Polarity::Negative, Copy-only policy confirmed (core-distribution.cc:305, marker-authority.cc:94), RFC 0062 requires 0060 so no front-loading. MAJOR-1 FIXED via concrete `impl !Copy for Task<i64>;`; MAJOR-2 FIXED with checker owning ZOM4095/join obligation and local-only verifiers (no dominance/path-sensitive text remains; IrInvariantRejected at ir-failure.h:121). All four NITs fixed; single-code discipline holds (only ZOM4095 user code). Two new non-blocking NITs: explicit matrix rows for Task<i64> outside the spawn/join pair and for cross-module imported callees (condition 5 needs body facts) - both FIXED in the same pass. No BLOCKER/MAJOR remains. |
| runtime-memory | freestanding TU, stack/TCB, raw syscalls, panic | APPROVE | 2026-11-15 (re-review) | Round 1 REQUEST-CHANGES (3 MAJOR). Re-review re-derived the pre-push/pop/call arithmetic against SysV and confirmed r12 callee-saved TCB flow, direct-call idiom matching runtime/entry-linux-x86_64.S:9, two-symbol abort fold (link-plan-codec.cc:256-271 enforces domain/order), and the single-mapping CLEARTID lifecycle with no UAF/double-free. All round-1 NITs verified against real CMake/fixture/mutex/thread/TargetName sources. Six new non-blocking NITs, five FIXED in the same pass: fixture flag attribution (real set is 5 flags, -fno-builtin is new), mmap+mprotect two-syscall guard idiom plus 16-byte TCB rounding, named abort status kTaskSpawnAbortExitStatus=70, corrected impact paths, leader-exit detach precondition sentence; the ud2-vs-hlt tail style NIT intentionally kept (ud2 is the explicit illegal-insn choice). No BLOCKER/MAJOR. |
| spec-audit | keyword/spec honesty, no unaccepted form | APPROVE | 2026-11-15 (re-review) | Round 1 APPROVE with one NIT (modifiers mislabeled AST nodes). Re-review confirmed the NIT FIXED at all three sites: hard tokens spawn/suspend own the only AST nodes (SpawnExpression 0x296/SuspendStatement 0x2e0), detached/blocking/priority are IDENTIFIER semantic-predicate productions folded into mod_flags/priority payload (ZomLexer.g4:682-693, ZomParser.g4:80-106, expression-parser.cc:202-262, schema.yml:577-583). Full spec-honesty re-check of the rewrite passed: grammar claims match g4 spawn/expr/suspend rules, ZOM4095 drain real, i64-only rationale verified (no LIR cast statements, tag 0x0c free), no invented keywords, guide example and concrete negative marker parse (marker_impl_negative_pos_14), fail-close matrix aligned with spec chapter 15, ASCII clean, Mermaid valid. One new NIT (wrong compiler/driver impact globs) - FIXED. |
| verification | native-run, CTest lane, fail-close coverage | APPROVE | 2026-11-15 (re-review) | Round 1 REQUEST-CHANGES (5 test-plan MAJOR). Re-review verified all infrastructure real: privileged gate options.cmake:21-43 consumed driver/CMakeLists.txt:69 with byte-identical labels/TIMEOUT 180; WIFSIGNALED precedent panic-test.cc:74-76; diagnostics lane and Error [ZOM409x]:/CHECK-NOT conventions real; every matrix user row names ZOM4095 and the internal row names IrInvariantRejected (ir-failure.h:121); parity CLI and 22+2+4 snapshot keys match 1:1; ztest homes for fault 0x13 (lir-verifier-test.cc) and fact mismatch (hir-module-test.cc); TargetName 64-byte limit real (canonical-scalar.cc:32,119; zomc.cc:583). Two new non-blocking NITs: wrong impact globs for link-plan-codec/executable-inspector (actually under compiler/ir/link and compiler/ir/publication) - FIXED; spawn-failure trigger/assertion now pinned to setrlimit(RLIMIT_AS) plus WIFEXITED/message assertion - FIXED. No unmeasurable or invented mechanism remains. |

## Decision Record

ACCEPTED on 2026-11-15. All six required owners recorded genuine agent-review
approvals. Round 1 returned five REQUEST-CHANGES and one APPROVE; the RFC was
rewritten in place to resolve every BLOCKER/MAJOR, and round-2 re-reviews
approved concurrency, binder-checker, runtime-memory, spec-audit, and
verification. ir-backend found one additional blocking MAJOR in round 2 (the
ExternCall zero-argument arity contradicting the fixed two-parameter runtime
ABI) plus precision NITs; those were fixed and approved in a focused round 3.
Key accepted contracts: i64-only first slice; TCB-pointer handle in one
mmap-plus-mprotect mapping reclaimed by one munmap; concrete
`impl !Copy for Task<i64>;` pending RFC 0062 generic marker grammar; musl
pre-push/pop/direct-call trampoline; checker-owned join obligation with
local-only verifiers; ExternCall tag 0x0c, LIR fault 0x13, translation fault
0x0a, MIR terminators 0x08/0x09; two-symbol runtime with the spawn-failure
abort folded into `__zom_task_spawn`; privileged non-sandbox test lane.
`python3 scripts/check-rfc.py` reports no violation for RFC 0060, and the
document is pure ASCII. With this decision the concurrency pillar RFCs
0060-0065 are all ACCEPTED.

## Implementation Tracker

Status: IMPLEMENTING on branch `rfc0060-task-runtime`. Slices follow the RFC
Implementation Plan order. Each slice is independently verifiable and keeps
all not-yet-admitted shapes on `ZOM4095`.

### Status convergence evidence (2026-11-23)

`python3 scripts/check-rfc.py` reports zero findings for RFC 0060 and RFC 0066
(`python3 scripts/check-rfc.py 2>&1 | grep -E '0060|0066'` prints nothing; the
global run exits 1 only for the unrelated RFCs 0048, 0054, 0057, and 0059). The
RFC 0060 `implementation:` field points here, and this tracker maps every slice
to a landed commit and a runnable test.

### Remaining items (2026-11-23)

Every open item below carries an owner and the prerequisite that blocks it.
Nothing on this table is closed without a landable slice behind it.

| Item | Owner | Prerequisite / wall |
|---|---|---|
| Lowering more than one spawn/join pair in one function | ir-backend | The combined detector, HIR pair model, and LIR module lowerer each model exactly one pair (`ownedCombinedTaskCallNodes`, the twelve-node verifier stride, the single spawn+join+return chain); an N-pair generalization of the HIR pair model and the LIR module lowerer must land together. |
| Slice 5b: LIR cast carrier and multi-width handles | ir-backend | An RFC-level scope change admitting more than the `i64` handle width; LIR has no cast statement (opcode `0x0c` free). |
| Slice 5c: RFC 0062 generic marker replacing `impl !Copy for Task<i64>;` | rfc / binder-checker | RFC 0062's generic and conditional marker grammar plus marker-builder generic parameters. |
| Slice 5d: detached leader-exit switch | concurrency | Detached-spawn admission plus its no-join obligation; detached spawn is `ZOM4095` today and the worker exit already uses `SYS_exit` (60). |

Reconciliation (2026-11-23): slices 1-4 are Complete and map to landed commits
and tests (column 4). The ACCEPTED first slice is delivered end to end: `zomc
run` executes an admitted spawn/join to a real exit code, the fail-close matrix
rejects malformed shapes with `ZOM4095` instead of an internal error, and the
spec, design note, and parity snapshot match the implementation. Two items
remain open and are not part of the first accepted slice: (1) slice 5
follow-ups below - the seccomp clone/futex policy is complete, while the LIR
cast carrier, the RFC 0062 generic marker, and the detached leader-exit switch
keep the prerequisites recorded there; (2) the HIR combined-task shape now
admits the literal and parameter spawn argument forms and a receiverless method
body, while multiple task pairs in one function still drains `ZOM4099`
with their walls recorded there; task operations inside a receiverless method
body are now Complete. The RFC stays IMPLEMENTING until these are resolved.

Matrix-fixture progress (2026-11-23): the non-i64 argument-width rows now have
dedicated conformance fixtures asserting `ZOM4009` - a raw pointer
(`task_spawn_raw_pointer_arg_neg_75`), a struct aggregate
(`task_spawn_aggregate_arg_neg_76`), and a bool
(`task_spawn_bool_arg_neg_77`) - verified with `lit
tests/conformance/runners/diagnostics --filter=...` exit 0 and
`check-ast-coverage.py` exit 0. A capturing entry is rejected as `ZOM4095`
with the whitelist note `ZOM4147` by the conformance fixture
`task_spawn_capturing_entry_neg_78` after the join-once dominance and escape
walks stopped descending into nested closure bodies (a closure literal's
internal `return` is its own callable's exit, not the spawn caller's); verified
with `lit tests/conformance/runners/diagnostics --filter=task_` exit 0 and
`check-ast-coverage.py` exit 0, plus `body-generic-nominal-instantiation-test`
32/32. The Task-as-return or aggregate-field row still reported `ZOM4120` (the
imported generic handle is not nameable in those positions), so closing it as
`ZOM4095` first required resolving the imported type there; the 2b-2 record below
delivers that.

Boundary gate after the matrix-fixture work (2026-11-23): full
`ctest --preset default` over 325 tests, 100% passed, ctest process exit 0, log
`/tmp/zom-w6/gate-ctest-G2.log`, total 1084.72s. The row still open in this
group is Task-as-return or aggregate-field (`ZOM4120`): signature-fact type
resolution resolves a parameter or return annotation only against the local
module bindings and does not consult the imported signature view, so the checker
emits `ZOM4120` before the body checker's join-once pre-pass runs. Closing it as
`ZOM4095` needs the signature-fact type resolver to fall back to the imported
view for these positions, which is a protected-area change with broad
regression surface and needs its own red-first slice; delivered as 2b-1/2b-2
below.

2b-1 plumbing (2026-11-23): red evidence saved at
`/tmp/zom-w6/2b-red/current-output.log` - a `class Holder { task: Task<i64>, }`
field reports `ZOM4120` at 3:11 and `fn make() -> Task<i64>` reports `ZOM4120`
at 2:14 (it should be `ZOM4095`). The plumbing slice threads the requester
imported signature view into `SignatureFactsBuildInput` (`const
cross_module::ImportedSignatureView* importedSignatures`, null-safe) and builds
that view before the module's signature facts inside the SCC-ordered Phase-2
loop, so it is available for the 2b-2 resolver change. No diagnostic code,
projector, or resolution logic changed: the two red cases still report
`ZOM4120`, and existing output is unchanged. Verified with full `ctest --preset
default` 325/325 100% passed, ctest process exit 0, log
`/tmp/zom-w6/gate-ctest-2b1.log`, total 1121.84s (the lit diagnostics lane is
part of that run, so every diagnostic expectation is byte-identical).

2b-2 handle-position diagnostics (2026-11-23): both red cases now report
`ZOM4095` at the same spans the red evidence recorded - the `class Holder { task:
Task<i64>, }` field at 3:11 and `fn make() -> Task<i64>` at 2:14 - instead of
`ZOM4120`. The signature type builder resolves an otherwise-unresolved named type
through this module's recorded import bindings (`resolvedImports()`), requires
that binding to be authorized by the requester's verified imported signature view
(`ImportedSignatureView::authorization` on the semantic-import target), and
compares the instantiated nominal type with the spawn intrinsic's recorded ground
handle type (`IntrinsicRoleRegistry::handleTypeOf(TaskSpawn)`); any name, kind, or
type-argument mismatch falls back to `ZOM4120`. Only the return-type and
field-type builders receive the handle type, so a parameter annotation and every
other unresolved position keep `ZOM4120`: the position discrimination is
capability-scoped rather than AST-parent-scoped. No projector change was needed
because signature failures map through `static_cast<DiagID>`. New conformance
fixtures: `task_handle_field_return_neg_79` (field and return, two `ZOM4095`) and
`task_handle_param_neg_80` (parameter, `ZOM4120`). Before/after on the two red
cases: 2 `ZOM4120` -> 2 `ZOM4095` at identical spans; every other existing
diagnostic is byte-identical (the full lit lanes are part of the gate). The two
diagnostics expectation files are hand-written with a `REGEN-SKIP` marker because
the snapshot generator drops the `04-expressions/` segment when it normalizes a
corpus-relative diagnostic path. Verified with full `ctest --preset default`:
325/325 100% passed, ctest process exit 0, log
`/tmp/zom-w6/2b2-ctest-final2.log`, total 1248.25s (the diagnostics lane runs 283
checks, all green, including the two new fixtures), and
`scripts/run-repo-lint.sh` exit 0, log `/tmp/zom-w6/2b2-repolint.log`.

### Group 1: HIR widening (2026-11-23)

The combined spawn-join body now admits the literal and parameter spawn argument
forms in addition to the owner-local seed form. The tree shape classifier claims
a three- or four-statement layout (the seed `let` is optional), the HIR builder
recovers the argument form from the checker task facts (callable parameter, owner
local with seed, or scalar literal), the HIR verifier checks the ten-node stride
for the literal/parameter forms and the twelve-node stride for the owner-local
form, and the LIR combined lowerer emits whichever argument record the form
declares. Status per shape:

- **Literal spawn argument** (`let task = spawn compute(21); let answer =
  task.join(); return answer;`): Complete. Integration fixture
  `task-spawn-literal-consumer` runs to exit 42 through `zomc run`, verified with
  `tests/tools/check-native-run.py` over the new case, the existing
  `task-spawn-consumer` case, and the spawn reject case (exit 0).
- **Parameter spawn argument** (`fn run(n: i64) { let task = spawn twice(n);
  ... }`): frontend, HIR, and MIR complete - the shape no longer drains
  `ZOM4099` and `zomc compile --check` is clean. Native execution is not
  reachable yet: a parameter-taking caller lowers to symbol `zom.caller` rather
  than `zom.module_init` (`moduleEntrySymbol`), and the task module lowerers run
  only for a module with exactly two MIR functions, so a runnable program would
  need entry -> spawner -> thunk (three functions), which no module lowerer
  covers. Prerequisite: general multi-function module lowering / entry-point
  selection, the RFC 0043 gap already recorded in `AGENTS.md` item 4.
- **Multiple task pairs in one function**: still `ZOM4099`. Wall: the combined
  detector admits exactly one spawn and one join per owner
  (`ownedCombinedTaskCallNodes`), the HIR builder and verifier model one pair,
  and the LIR combined lowerer emits exactly one spawn + join + return block
  chain; the natural `return a + b` tail also needs an arithmetic assign in the
  return block. Prerequisite: an N-pair generalization of the HIR pair model and
  the LIR module lowerer together (the checker task facts already support
  repetition).
- **Task operations inside a receiverless method body**: Complete. The tree
  shape classifier claims the combined layout for methods too, the HIR
  receiver-borrowed pre-gate admits a combined-task method body, and the
  fact-driven combined branch resolves method visibility and linkage from the
  member signature scope and reads the parameter list from
  `kMethodDeclParamsIdWord`. Integration fixture `task-spawn-method-consumer`
  runs to exit 42 through `zomc run`, verified with
  `tests/tools/check-native-run.py` over the method case, the literal case, the
  original owner-local case, and the spawn reject case (exit 0). A
  receiver-taking method keeps its drain: the combined branch rejects any
  non-receiverless callable.

### Slice 5 follow-ups (2026-11-23)

- **seccomp clone/futex policy**: Complete. The runtime-phase filter admits
  x86-64 syscalls 56 (clone) and 202 (futex), and AArch64 220/98, all with
  `ArgumentPolicy::None`; the bootstrap phase is unchanged so its posture does
  not widen. Command:
  `build-sanitizer/tests/unittests/compiler/driver/package-linux-sandbox-policy-test`
  (4/4 passed; also `ctest --preset default -R package-linux-sandbox-policy-test`),
  which asserts clone and futex are admitted on both architectures and
  re-baselines the two runtime drift hashes.
- **LIR cast carrier and width widening**: Not reachable within the accepted
  contract. RFC 0060 accepts exactly one handle width (`i64`), and no admitted
  source construct needs a cast, so there is no in-scope behavior to close; LIR
  has no cast statement (opcode `0x0c` is free). Prerequisite: an RFC-level
  scope change admitting multi-width handles, then its own LIR-cast slice with a
  validator rule, LLVM translation, and a native test.
- **RFC 0062 generic marker replacing `impl !Copy for Task<i64>;`**: Not
  reachable within this RFC. Prerequisite: RFC 0062's generic and conditional
  marker grammar plus marker-builder generic parameters; the concrete negative
  impl remains the accepted stand-in until then.
- **Detach leader-exit switch**: Not reachable within the accepted contract. The
  worker exit already uses `SYS_exit` (60) in the trampoline, so a spawned task
  never tears down its siblings, and detached spawn itself is rejected
  (`ZOM4095`), so there is no detached-leader exit to switch yet. Prerequisite:
  detached-spawn admission plus its no-join obligation.

Batch boundary gate (2026-11-23): full `ctest --preset default` over 325 tests,
100% passed, ctest process exit 0, log `/tmp/zom-w6/g1-ctest-gate.log`, total
1172.54s; `scripts/run-repo-lint.sh` exit 0, log
`/tmp/zom-w6/g1-repolint.log`. The `native-run-cli` case list now includes
`task-spawn-literal-consumer` beside `task-spawn-consumer`, and the sandbox
policy test re-baselined only the two runtime drift hashes.

Batch boundary gate after the method slice (2026-11-23): full
`ctest --preset default` over 325 tests, 100% passed, ctest process exit 0, log
`/tmp/zom-w6/g1-method-ctest.log`, total 1308.83s; `scripts/run-repo-lint.sh`
exit 0, log `/tmp/zom-w6/g1-method-repolint.log`. The `native-run-cli` case list
now runs the owner-local, literal, and receiverless-method task fixtures to exit
42 and still rejects the spawn reject case.

| Slice | Change | Status | Verification |
|---|---|---|---|
| 1 | Freestanding `runtime/syscall/` raw stubs and `runtime/task/` (TCB, one mmap+mprotect mapping, asm trampoline, `__zom_task_spawn`/`__zom_task_join`), CMake freestanding OBJECT target, no compiler changes | Complete | `task-runtime-integration` privileged ztest (computed result, two-word zero-arg ABI, alignment probe, multi-task determinism, guard-page SIGSEGV, setrlimit abort exit 70, illegal-instruction trap); see the Slice 1 record below |
| 2 | Concrete `impl !Copy for Task<i64>;`, checker whitelist and spawn/join facts with codecs, join-obligation check, note-refined ZOM4095 | Complete | `body-generic-nominal-instantiation-test` (join-once conditions, spawn/join facts, whitelist, `impl !Copy` negative marker ztest) and diagnostics lit fixtures `task_join_repeated_neg_70`, `task_join_unjoined_neg_71`, `task_spawn_anonymous_neg_72`, `task_spawn_non_i64_entry_neg_73`, `task_spawn_arity_neg_74` |
| 3 | Binder thunk identity, HIR nodes with local fact cross-checks, MIR 0x08/0x09 with codec and 11 ownership walker arms, LIR ExternCall 0x0c + linkage field + faults 0x13/0x0a, LLVM lazy extern | Complete | RFC 0066 G4 slices: `hir-module-test`, `built-mir-test`, `instance-fixpoint-test`, `lir-translation-validator-test`, `llvm-translation-test`; see `0066-g4-handoff.md` |
| 4 | Native `zomc run` end-to-end admitted spawn/join, conformance triplets, parity re-record, spec chapter 15 rewrite | Complete | `native-run-cli` runs `task-spawn-consumer` to exit 42; corpus parity 1193 sources byte-parallel; spec chapter 15 rewritten to the lowered subset |
| 5a | seccomp clone/futex policy extension | Complete | Command `build-sanitizer/tests/unittests/compiler/driver/package-linux-sandbox-policy-test` (4/4; also `ctest --preset default -R package-linux-sandbox-policy-test`): clone(56)/futex(202) on x86-64 and 220/98 on AArch64 admitted in the runtime phase, bootstrap posture unchanged, runtime drift hashes re-baselined |
| 5b | LIR cast carrier and width widening | Unreachable within the accepted contract: RFC 0060 admits exactly one handle width (`i64`) and no admitted construct needs a cast (LIR has no cast statement; opcode `0x0c` free). Prerequisite: an RFC-level multi-width scope change, then a LIR-cast slice with validator rule, LLVM lowering, and a native test | Not applicable - no in-scope construct |
| 5c | RFC 0062 generic marker replacing `impl !Copy for Task<i64>;` | Unreachable within this RFC. Prerequisite: RFC 0062's generic and conditional marker grammar plus marker-builder generic parameters | Not applicable - owned by RFC 0062 |
| 5d | detach leader-exit switch | Unreachable within the accepted contract: the worker exit already uses `SYS_exit` (60), and detached spawn is rejected with `ZOM4095`, so no detached leader exit exists to switch. Prerequisite: detached-spawn admission plus its no-join obligation | Not applicable - detached spawn is not admitted |
| 5e | task operations in a receiverless method body (group 1 follow-up) | Complete | `task-spawn-method-consumer` exits 42 via `zomc run`; `check-native-run.py` over method + literal + owner-local cases + spawn reject case, exit 0 |

### Slice 1: Freestanding Task Runtime (2026-11-15)

Scope: the runtime substrate only, with zero compiler changes. It validates the
riskiest accepted contracts (raw-clone ABI, musl pre-push trampoline
alignment, CLEARTID race-free reclamation, single-mapping lifecycle, two-symbol
abort fold) before any IR work. A hosted ztest links the freestanding OBJECT
and drives the two exported symbols directly.

Status: implemented and green. Files added: `runtime/syscall/syscall.h` (raw
3/5/6-arg x86-64 stubs, no libc), `runtime/task/task.{h,cc}`,
`runtime/task/trampoline-x86_64.S`, the freestanding `zom-task-runtime` OBJECT
target, and the gated `task-runtime-integration` ctest (six cases: computed
result, two-word zero-arg ABI, entry alignment, eight-task determinism,
guard-page SIGSEGV, setrlimit abort exit 70). Verified with repeated tight
loops, a 200-task stress run, and three ctest repetitions.

Implementation corrections forced by measurement (folded back into the RFC, so
the spec matches the code):

1. Raw `clone(2)` argument order. The syscall order is `(flags, child_stack,
   parent_tid, child_tid, tls)` with child_tid in `r10` and tls in `r8`; the
   C ABI places the fourth C argument in `rcx`, so the asm bridge moves
   `rcx -> r10`. An earlier draft passed tls in the child_tid slot and the
   SETTID word was never written.
2. The join futex must be SHARED `FUTEX_WAIT`, not `FUTEX_WAIT_PRIVATE`. The
   CLEARTID wake the kernel emits in `mm_release` is always a non-private futex
   operation, and private/shared waits use separate hashes; a private waiter
   hung forever under tight scheduling. General userspace parking stays
   private; only the clear-TID join wait is shared.
3. The `child_tid` word is seeded with a non-zero sentinel before `clone` and
   never written again by the parent. Writing it to zero after `clone` raced
   the kernel SETTID/CLEARTID stores when a child exited before the parent
   returned from the syscall, producing stale-zero joins. The three states are
   now sentinel (not scheduled), positive tid (running), zero (exited).
4. The result publish/read pair uses an explicit `mfence`/`lfence` so a
   fast-exiting task cannot expose a stale zero result slot alongside the
   cleared word.

Build note: `enable_language(ASM)` moved to the top-level `CMakeLists.txt`
under the Linux x86-64 guard so the privileged test directory (processed after
`runtime/`) can compile its own `.S` alignment probe; the runtime-only
directory-scope enablement did not propagate.

### Slice 2a exploration: generic-instantiation capability wall (2026-11-15)

Goal was to add a corelib `Task<i64>` with a concrete negative `Copy` impl and
prove the marker authority accepts it. End-to-end ztest probes
(`compiler-session-test.cc`, four Rfc0060 characterization cases) found a wall
earlier than the marker layer, in the lowered body surface:

| Construct | Result |
|---|---|
| Generic class `Task<T>` declared, never instantiated in a body | clean |
| Non-generic nominal `Cell` instantiated in a body | clean |
| Non-generic `Cell` + `impl !Copy` + move then re-use | UseAfterMove (negative marker works) |
| Generic instance `Task<i64>` materialized in any body | ZOM4099 FunctionBodySemanticsUnavailable, with or without a marker impl |

So the concrete negative-marker path itself is sound (proven on the
non-generic nominal), but a `Task<i64>` value cannot currently flow through the
checker into HIR because body materialization of a generic nominal instance is
not in the supported function-body capability set. This is independent of RFC
0060 and of ZOM2101: no invariant fires; the construct is valid source that the
lowered surface drains via `rejectUnsupportedFunctionBodyConstruct`
(body-checker.cc:7831).

Implication for the plan: Slice 2 cannot land the user-visible `Task<i64>`
type end to end until generic nominal body instantiation is enabled (a
checker/HIR capability slice in its own right, spanning type substitution in
body lowering). The four characterization tests pin the current behavior so the
enablement is a deliberate change. Decision recorded here; no spawn behavior was
changed and all spawn shapes still drain ZOM4095.

### Generic-instantiation wall quantified (2026-11-15)

Backtrace under gdb localized the ZOM4099 path:
`BodyChecker::check` (body-checker.cc:10023) calls `buildStructLiteral`, which
returns none, then `drainUnsupportedBodyConstruct` (8194) emits
FunctionBodySemanticsUnavailable. The single decisive check is
body-checker.cc:2715: `if (nominal.arguments.size() != 0) return zc::none;`
inside `buildStructLiteral` - an intentional "closed nominal only" slice gate,
not a missing data structure.

Scope of enabling it: the same closed-nominal assumption
(`NominalTypeData.arguments` must be empty) is repeated at roughly fourteen
sites in body-checker.cc, spanning struct-literal construction (2715),
owner/parameter field-shape resolution (2275, 2333), inherent-method receiver
shapes (4263, 4416, 6621, 6676), concrete method calls (6263, 3254, 3284),
dyn erasure (1046), and the body-shape admission predicate (8077). Each site
would need substitution-aware handling rather than a blanket none. The HIR
layer itself already carries `NominalTypeData{definition, arguments}`
(hir-builder.cc:392, 3776) and does not universally reject arguments, so the
wall is concentrated in checker body-fact emission, not in the IR data model.

Assessment: this is a focused but multi-site checker capability slice (one
subsystem, ~14 coordinated gates plus their ztests), not a cross-compiler
rewrite. It is a strict prerequisite for a generic `Task<i64>` and also
unblocks generic nominal bodies generally. The alternative non-generic
`TaskI64` design avoids every one of these gates because a zero-argument
nominal already lowers.

### Why the gates cannot be opened one at a time (2026-11-16)

An attempt to open only the struct-literal gate (body-checker.cc:2715) plus a
substitution-aware field-shape helper confirmed the checker-side fix is
technically sound - the body checker stopped rejecting and produced the
aggregate fact - but it could not be accepted as an independent slice:

1. The checked-facts repository is staged and only published after the FULL
   pipeline succeeds (compiler-session.cc:3489 adopts into a staged repo; an HIR
   failure discards it, so `getCheckedFactsRepository()` stays none). There is
   no observable green state where checker passes but HIR fails.
2. With gate 2715 open, the rejection moved downstream into HIR
   (`HirBuilder::build` -> `rejectHirCapability`, hir-builder.cc:16302 via
   `matchCallThenLocalArithmetic`), still surfacing as ZOM4099. The HIR layer
   has its own generic-aggregate acceptance assumptions.

Conclusion: generic nominal body instantiation is a horizontal slice that must
land checker AND HIR together to produce any verifiable test. It cannot be
incrementally decomposed into independently green gate-by-gate commits. The
single-gate experiment was reverted to keep the tree at the green baseline; the
four Rfc0060 characterization tests remain as the pinned pre-state. This
sharpens the path-1-vs-path-2 decision: path 1 is a single larger cross-layer
change (checker ~14 gates + matching HIR acceptance + ztests), whereas path 2
(non-generic TaskI64) needs none of it.

## Slice 2 Prerequisite Design: Generic Nominal Body Instantiation (2026-11-16)

### Decision

Path 1: enable generic nominal body instantiation on the normal generic path.
No `TaskI64` or other per-element concrete type is introduced. A value-carrying
task handle must be `Task<T>`: every mature language with a typed join result
uses a generic handle (`JoinHandle<T>` in Rust, `Task<T, Failure>` in Swift,
`std::future<T>` in C++). The only concrete non-generic handle in industry use
(Zig `std::Thread`) carries no result, which contradicts this RFC's TCB result
slot. A concrete per-width name would also violate the no-forward-compatibility
and unversioned-internal-contract rules by creating a migration epoch.

This capability is a hard prerequisite for the whole concurrency pillar, not a
Task-specific convenience: RFC 0063 defines `Sender<T>`, `Receiver<T>`,
`Mutex<T>`, `RwLock<T>` as core generic value types and states its conditional
marker rules are "UNREPRESENTABLE today" without generic marker work; RFC 0062
records that the marker builder "passes an empty generic parameter list" and
that "RFC 0063 depends on it". Generic nominal values that cannot materialize in
a body block every one of these handles.

### Scope

In scope:

1. A generic nominal struct/class instantiated in a function body: struct
   literal construction, owner-local binding, owner-local field projection
   read, and return of the projected value, including multi-parameter generic
   types so the mechanism is arity-general rather than Task-specific.
2. The concrete negative marker impl `impl !Copy for Task<i64>;` already
   accepted by the grammar and signature facts, exercised on an instantiated
   value.
3. One HIR carrier widening (i32 to i32/i64) required for the RFC 0060 target
   field width.

Explicit non-goals: generic method receivers and method calls (ZOM4125 rails),
generic concrete-to-dyn erasure (ZOM4124 rail), generic nominals as by-value
call arguments, generic functions returning nominals (RFC 0056 carrier rail),
enum generic instantiation, spawn/join checker facts and IR nodes (RFC 0060
Slices 2-3), generic/conditional marker grammar (RFC 0062), and any HIR node or
fact-schema change. Every non-goal keeps its current diagnostic.

### Verified mechanism facts

1. Instantiated nominal types already resolve and intern inside bodies.
   `resolveClosedSourceType` means "no free type parameter", not "zero type
   arguments"; `SourceTypeBuilder` builds
   `NominalTypeData{definition, arguments}` for any arity
   (signature-facts.cc:1638-1702). The wall is a set of explicit body-checker
   gates, not the type system.
2. The canonical substitution machinery is production-proven:
   `type::semantic::substituteType` plus `TypeSubstitution{parameter, argument}`
   already drives generic function calls (body-checker.cc:6118-6155) and walks
   every type branch including nominal arguments (type-substitution.cc). The
   instance mapping is a positional zip of
   `NominalSignature.genericParameters[i].parameter` to
   `NominalTypeData.arguments[i]`, with arity, ordinal, owner, and uniqueness
   validation already implemented twice (marker-proof.cc:451-484,
   ownership-event-overlay.cc:1248-1281).
3. Checked facts, their codec, HIR nodes, and MIR are genericity-agnostic.
   `CheckedAggregateFact.resultType` and each
   `AggregateElementFact.destinationType` already hold arbitrary semantic type
   ids; the canonical encoder has no closed-shape logic
   (checked-facts.cc:974-1015); `HirNominalAggregateExpression` stores an
   opaque type id and never inspects arguments. No schema, codec, or node-field
   change is required.
4. The marker proof engine already substitutes generic nominal components,
   covered by the passing ztest `MarkerProofEngine substitutes and interns
   generic nominal components` (marker-proof-test.cc:851). The ownership
   overlay enumerates substituted stored fields
   (ownership-event-overlay.cc:1292-1329). Opening the value gates needs no new
   marker machinery.
5. The native path already admits i64. The simple field-projection-return
   shape folds the field read at LIR time
   (compiler/lir/mir-to-lir.cc:1074-1161, `lowerAggregateFieldInitializer`)
   and selects the carrier through `integerCarrierFor`, whose width table maps
   I64/U64 to Bit64 (compiler/lir/mir-to-lir.cc:45-47). The exact two-statement target
   (one binding, one return) matches MIR `buildAggregateLocalReturn`
   (compiler/mir/build/mir-builder.cc:2412-2499); `buildLocalFieldProjectionReturn`
   (compiler/mir/build/mir-builder.cc:2283) requires at least three statements and covers the
   write-then-read variant. MIR strategies compare opaque type ids and field
   `DefId`s only; no MIR or LIR code reads `NominalTypeData.arguments`.

### Empirical i64 probe matrix (measured 2026-11-16, pre-change `zomc compile --check`)

Probes against the current sanitizer build, using throwaway packages outside
the source tree:

| Body shape | Result |
|---|---|
| `struct Box32 { handle: i32 }`, literal field, field return | clean |
| `struct Box64 { handle: i64 }`, `Box64 { handle: 7 }`, field return | ZOM4099 |
| `struct Box64 { handle: i64 }`, field initialized from an `i64` local | ZOM4099 |
| Scalar `let x: i64 = 7; return x;` | clean |
| Scalar `return 7;` from an `-> i64` function | clean |

Two independent i64 barriers exist, not one. Barrier 1 is checker-side:
`expectedLiteralType` (body-checker.cc:6867) has no `ObjectProperty` case, so
a literal inside a struct-literal field receives no expected-type hint, defaults
to i32, and the field comparison at 2794 takes the
`UnsupportedIntegerField` drain (2813-2821 -> ZOM4099 at 10077-10080). Scalar
positions already propagate expected types, which is why the scalar i64 probes
pass. Barrier 2 is the HIR i32-only gate at
compiler/hir/build/hir-builder.cc:7588-7599.

The local-initialized i64-field row has a distinct, also checker-side
boundary: identifier NodeType facts are main-loop productions, so the
struct-literal pre-pass (10019-10029) cannot resolve an identifier element and
`buildStructLiteral` returns `UnsupportedFieldValue` (2775-2783), drained
terminally at 10039-10043 before the main loop runs. The HIR per-element
literal-fact requirements (compiler/hir/build/hir-builder.cc:5443-5449 and
7609-7616) are a second, currently unreached backstop on the invariant
(`MissingRequiredFact`/`InvalidFact`) rail, not the producing boundary. This
slice touches neither element source-node kinds nor that contract, so the
boundary stays locked; the paired drain test must name the checker pre-pass in
a comment so a future HIR gate move cannot be misread as changing it. Admitted
aggregates remain literal-initialized, matching every aggregate HIR shape
today.

### Design

#### Substitution representation

No new type or fact is introduced. A shared substitution helper under
`compiler/checker/facts/` maps a resolved `NominalTypeData` instance plus its
`NominalSignature` to a `zc::Vector<TypeSubstitution>` using the same
validation as the two existing private implementations, then callers invoke
the canonical `substituteType` on each declared field `ValueSignature.type`.
The substitution-aware field resolver returns the field `DefId`, its
substituted type, and mutability.

Helper placement is settled at review: a shared facts-layer helper, not a
third private copy. The two existing copies
(marker-proof.cc:451-484 and ownership-event-overlay.cc:1248-1281) are
near-identical soundness-sensitive validation (arity, ordinal, owner,
uniqueness); a third copy would make divergence a type-soundness bug and
conflicts with the no-deferred-refactoring rule. Shared-change gate record:
owning module is `compiler/checker/facts`, whose existing consumers already
include the body checker (body-checker.cc includes
`compiler/checker/facts/scalar-literal-facts.h`) and the ownership overlay
(ownership-event-overlay.cc includes `compiler/checker/body/marker-proof.h`,
so the edge ownership -> checker exists and is not reversed); the helper's
inputs (`CheckerIdentityAuthority`, `NominalSignature`, `NominalTypeData`) are
all facts/type-layer residents, so placement in `compiler/type/` would invert
dependencies. All three call sites (body checker, marker proof engine,
ownership overlay `genericSubstitutions`) are re-pointed in the same commit;
behavior is identical, guarded by the existing marker-proof ztests and the
170-case ownership overlay suite. The separate `ComponentTypeRebuilder`
duplication is explicitly out of scope and remains a later cleanup.

#### Checker gate dispositions (body-checker.cc)

| Site | Construct | Disposition |
|---|---|---|
| 1823 `nominalFieldShape` | root field resolver | Open: accept generic owner, return substituted field type |
| 2715 `buildStructLiteral` | struct literal aggregate fact | Open: substitute declared fields before element conformance at 2794-2832 |
| 2275 `ownerLocalFieldShape` | `local.field` place shape | Open: pass receiver arguments to the field resolver |
| 2333 `parameterFieldShape` | `parameter.field` place shape | Open: same |
| 3254 / 3284 `isUnsupportedResolvedMemberRead` | unclaimed member-read classification | Widen: treat any nominal as capability-classified so an unresolvable member keeps draining ZOM4099/ZOM4125 instead of reaching the `MissingRequiredFact` invariant at 8172. Known fields are claimed upstream and never reach this classifier |
| 6867 `expectedLiteralType` + 2813 `UnsupportedIntegerField` | integer literal in an aggregate field | Widen via expected-type propagation, not a coercion: add an `ObjectProperty` case that resolves the enclosing struct literal's nominal type, substitutes the named field's declared type, and returns it as the literal's expected type. The scalar literal emitter then produces the field's integer width directly, `sourceType == destinationType`, and the 2813 drain never fires. No coercion adjustment or HIR element contract is introduced |
| 1046 dyn erasure, 6621/6676 impl-head calls | generic erasure | Keep ZOM4124 |
| 2440 (`enclosingMethodReceiver`), 4263, 4416, 6263 method receivers/calls | generic methods | Keep ZOM4125 rails |
| 8077 by-value struct argument | aggregate call carriers | Keep current default drain |
| 5288-5293 `isMonoSliceCarrier` | generic calls returning nominals | Keep ZOM4099: the helper already admits i32/i64/bool; the nominal result is excluded by its non-primitive `return false` at 5289, not by a carrier-width rule |
| Enum shapes 1976/2093/2240 etc. | generic enums | Keep |

The two struct-literal production loops (pre-pass 10019 and main loop 12214)
both route through `buildStructLiteral`, so one helper change covers both.

#### HIR gate dispositions (compiler/hir/build/hir-builder.cc)

Exactly one change: the field-return carrier gate at 7588-7599 currently
requires every aggregate element to pass `isI32SemanticType` for
`returnsLocalField` without writes and `returnsDirectAggregateCall`. Widen it
to i32 or i64 using the existing `isI64SemanticType` helper. This stays
narrower than removing the gate because MIR/LIR emit integer carriers only;
the paired drain test locks non-integer carriers out. Every other HIR site is
shape-based and genericity-opaque, including the sequential-binding aggregate
construction at 5430-5471 (nominal-kind check only) and the verifier's opaque
id comparisons.

The gate is shared by two shape arms, and both were audited. The
`returnsDirectAggregateCall` arm widens too, but opens no new path: a generic
nominal as a by-value call argument stays blocked upstream at checker
`isByValueStructLocalArgument` (8077, zero-argument requirement), while a
non-generic i64-field aggregate already has a width-generic native rail
(`lowerByValueAggregateCallModule`, compiler/lir/mir-to-lir.cc:7129+, resolves elements via
`integerCarrierFor` with uniform-width check at 7245-7249; MIR
`buildByValueAggregateCallReturn` is width-opaque). The i32/i64 boundary
remains deliberately narrower than LIR's full integer table (Bit1/8/16 stay
drained at HIR); that is a future widening point, not this slice's concern.

#### Marker interaction

The RFC 0060 pinned interim stands: one concrete
`impl !Copy for Task<i64>;`, parseable today and recorded with
`Polarity::Negative` (signature-facts.cc:9941). Explicit facts take precedence
over structural derivation in `MarkerProofEngine::resolve`, so the
instantiation is non-Copy with no ZOM2101 involvement and no declaration-level
marker authority. Generic and conditional marker impls remain RFC 0062 work.

#### Diagnostic boundary

ZOM4099 rows that flip to valid: generic nominal struct literal, binding, and
owner-local field projection in the admitted shapes. Rows that keep their
codes: all method/dyn/argument/enum/carrier rails above, every other existing
ZOM4099 family, and all ZOM4095 spawn/suspend shapes (surface admission still
rejects every `SpawnExpression`; this slice ships no spawn fact). No diagnostic
is loosened: each opened gate admits a specific well-typed fact shape, and the
classifier widening preserves a clean drain for everything unclaimed.

### Three-layer verification

1. Checker unit contract test, new file
   `tests/unittests/compiler/checker/body/generic-nominal-instantiation-test.cc`,
   built on the `PrimitiveBinaryFixture` pattern: drive `BodyChecker::check`
   directly, verify and adopt the facts, and assert the
   `CheckedAggregateFact.resultType` is the one-argument nominal and each
   element `destinationType` equals the substituted field type. Include a
   two-parameter generic to prove positional arity, an i64-field literal case
   asserting the emitted literal fact already carries i64 (expected-type
   propagation, no widening adjustment), and a non-generic i64-field struct
   that pins the checker-barrier fix independently of genericity, matching the
   empirical probe matrix. This layer stops at checked facts: it cannot assert
   `UseAfterMove`, which is produced solely by the MIR-level ownership
   analysis (`compiler/ownership/facts/init.cc:1351`,
   `isOwnershipAnalyzedFunction` gated) and is unreachable from a
   body-checker fixture. Marker polarity itself, if needed at unit level, has
   its in-tree negative-polarity precedent in
   `compiler-session-package-test.cc:2303` (the marker-proof suite has no
   negative case today); it is not asserted in this file.
2. HIR unit contract test in `tests/unittests/compiler/hir/`: drive
   `CheckedModuleBuilder::build` and `HirBuilder::build` directly (the session
   publishes nothing on a downstream failure, so HIR success is only
   observable here; this establishes a new direct-builder assembly pattern;
   only the `CheckedModuleBuilder::build` half has an in-tree precedent at
   hir-module-test.cc:334) and assert the `HirNominalAggregateExpression`,
   binding, and field-projection pools. Three paired drain tests: (a) an
   f64-field instantiation still drains ZOM4099 at HIR (new coverage: nothing
   pins the 7588 i32-only behavior today, and the checker accepts the f64
   literal so the HIR origin is provable); (b) the local-initialized i64 field
   keeps its checker pre-pass `UnsupportedFieldValue` drain, with a comment
   naming body-checker.cc:2775-2783 -> 10039-10043 as the producing layer and
   the HIR literal-fact contract as the unreached invariant backstop; (c)
   method and dyn-erasure shapes keep ZOM4125/ZOM4124 unchanged.
3. End-to-end ztest: flip
   `CompilerSessionTest.Rfc0060GenericNominalInstantiationDrainsToBodyUnavailable`
   into an accepting test over the same `Task<i64>` source, asserting clean
   check and, if the full pipeline stays green as the mechanism analysis
   predicts, a native `zomc run` with the expected exit code through the
   registered package harness. Width evidence must be asserted at the LLVM IR
   or ELF object level (the runtime entry returns through `mov %eax, %edi`, so
   an exit code only proves the low 32 bits); the small-constant exit code is
   an additional end-to-end signal, not the width proof. Ownership coverage
   lives only at this layer: add a `Task<i64>` class case with a concrete
   `impl !Copy` asserting `UseAfterMove` on move-then-reuse (mirroring the
   existing `Rfc0060NonGenericNegativeCopyRejectsUseAfterMove`), plus a
   generic **struct** case (`struct Box<T> { value: T }` instantiated with
   i64) exercising move/reuse and clean drop, because the ownership overlay's
   generic `enumerateStoredFields` branch
   (ownership-event-overlay.cc:1292-1330) currently has zero generic coverage
   and soft-fails to a leaf node on substitution errors rather than ICEing.
   The other three original Rfc0060 characterization tests (the generic
   declaration, non-generic nominal, and non-generic negative-Copy cases) and
   the six privileged runtime tests remain untouched.

Build wiring: directory globbing does not cover every setting, so the new
checker test needs explicit `target_link_libraries(... PRIVATE checker)` and a
`set_tests_properties(... TIMEOUT ...)` entry in
`tests/unittests/compiler/checker/CMakeLists.txt` (session fixtures run up to
600s under ASan), following the existing body-test lines.

### Blast radius and rollback

Production changes span the body checker, the marker proof engine, the
ownership overlay (helper re-point only, behavior identical), one new shared
substitution helper under `compiler/checker/facts/`, one HIR gate, and new
tests. No public fact, codec, IR node, diagnostic catalog entry, grammar, or
corelib file changes. The shared helper is a pure extraction of validation
already exercised by the marker-proof and 170-case ownership overlay suites;
the dependency direction is unchanged because ownership already depends on
checker. The slice is one local commit with the pre-slice baseline (the four
pinned characterization tests) named as the rollback point; reverting restores
every drain and the two private helper copies verbatim.

### Review questions

1. Helper placement: SETTLED at independent review. Shared
   `compiler/checker/facts/` helper with all three call sites (body checker,
   marker proof engine, ownership overlay) re-pointed in one commit. A third
   private copy of the arity/ordinal/owner/uniqueness validation is rejected
   as a soundness divergence risk.
2. Is the i32/i64 HIR widening plus the field-position expected-literal-type
   propagation the correct minimal carrier boundary? SETTLED: the IR review
   verified the whole downstream (MIR, LIR, translation validator, LLVM)
   already derives Bit64 from the semantic carrier and has production i64
   object-emission coverage; an i32-only HIR gate would be an artificial wall
   above a capable native path. The i32/i64 line matches the exact carrier
   domain of `lowerAggregateFieldInitializer`; f64 keeps a real HIR drain.
3. Does the end-to-end target legitimately stop at generic value flow, with
   spawn/join type checking remaining a documented Slice 2-3 deliverable,
   given no spawn facts exist yet? SETTLED: yes. This slice is the generic
   nominal capability prerequisite; the checker spawn/join facts,
   join-obligation ZOM4095 logic, and HIR/MIR task nodes remain RFC 0060
   Slices 2-3 and are not reachable from any change made here.

### Independent review record (2026-11-16)

Two general-purpose agents reviewed the design in fresh contexts against the
live source; neither had a hand in authoring it.

| Review surface | Verdict | Outcome |
|---|---|---|
| Checker side, substitution, markers, diagnostics, architecture | APPROVE (round 2) | Round 1 REQUEST-CHANGES with no production-code BLOCKER. Three MAJOR: (M1) `UseAfterMove` cannot be asserted at a body-checker fixture because it is MIR ownership analysis; moved to the session layer with the non-generic precedent named. (M2) generic ownership overlay path had zero coverage and soft-fails; added a generic struct move/drop session case. (M3) helper must be a shared facts-layer helper re-pointing all three call sites; option B adopted with the shared-change gate recorded. Round 2 verified every resolution in source and approved; two documentation NITs (characterization-test count, marker-polarity precedent) fixed. |
| HIR/MIR/LIR, fail-closed boundary, test sufficiency | APPROVE | No BLOCKER. Three documentation MAJOR corrected: (M1) the local-initialized-field drain is the checker pre-pass `UnsupportedFieldValue`, not the HIR literal-fact carrier; (M2) the two-statement target lowers through `buildAggregateLocalReturn`, not `buildLocalFieldProjectionReturn`; (M3) the widened 7588 gate also covers `returnsDirectAggregateCall`, shown safe because generic by-value arguments stay blocked at checker 8077 and the non-generic i64 rail already natively supports uniform-width elements. NITs on path prefixes, the 12214 loop line, and Bit64 evidence at IR/object level all applied. |

### Implementation record (2026-11-16)

The prerequisite slice was implemented after both reviews approved, following
the design above exactly.

Production changes:

1. New shared helper `compiler/checker/facts/nominal-substitution.{h,cc}`,
   `signature::nominalTypeSubstitutions`, extracted from the two identical
   private validations. The body checker, marker proof engine, and ownership
   overlay all re-point to it in this change; the two file-local
   `TypeSubstitution` structs and the now-dead `definitionKey` helpers were
   deleted. The separate `ComponentTypeRebuilder` duplication was left out of
   scope as recorded.
2. `body-checker.cc`: `nominalFieldShape` now takes the instantiated
   `NominalTypeData` and returns the substituted field type; the struct-literal
   gate and the two field-projection gates accept instantiated nominals; the
   member-read classifier treats every nominal as capability-classified so an
   unknown member keeps its drain instead of reaching the invariant rail;
   `expectedLiteralType` gains a struct-literal property case that propagates
   the substituted field type, so an integer field literal adopts the field
   width directly with no coercion. Method, dyn-erasure, by-value argument, and
   mono-carrier gates are untouched.
3. `hir-builder.cc`: the one field-return carrier gate widened from i32-only to
   i32/i64 using the existing `isI64SemanticType` helper. No HIR node, fact,
   codec, diagnostic, grammar, or corelib contract changed.

Measured results (sanitizer build):

- The three new body-checker contract tests pass, including a two-parameter
  positional-substitution case and the non-generic i64 literal fact.
- The four new HIR tests pass: one generic aggregate/projection acceptance and
  three paired drains (f64 field, non-literal element, generic method).
- The Rfc0060 drain characterization flipped to an accepting pipeline test;
  the generic-struct move/reuse case yields UseAfterMove and the single-move
  case reaches ownership-checked MIR, exercising the overlay generic branch.
- Native runs through the registered package harness: `Task<i64>` and the
  non-generic i64 struct exit 7; the two-parameter `Pair<i64, i32>` exits 9.
  A new `generic-i64-aggregate-consumer` native fixture is registered in the
  LLVM-gated `native-run-cli` CTest for object-emission width evidence.
- Fail-closed probes confirm f64 fields and non-literal elements keep ZOM4099,
  generic methods keep ZOM4125, and `spawn` keeps ZOM4095.

## Slice 2 Design: Spawn/Join Checker Facts And The Task Type Decision (2026-11-16)

### Blocking design decision: where the `Task<i64>` type and `join` live

Slice 2 cannot start without settling this, and every option except C touches
the corelib public surface or a wall already measured in this branch.

Facts established by source reconnaissance:

1. There is no `Task` corelib type today; the only `Task` symbol is an
   unrelated thread-pool struct in `compiler/basic/thread-pool.cc`.
2. There is no compiler-synthesized built-in nominal anywhere: grep for
   builtin/synthetic nominal producers in checker/binder/identity returns
   nothing. Built-in operations exist only as `PrimitiveCallable` wrapping a
   `PrimitiveOperation` enum (checked-facts.h:317), which has no nominal type
   and no method syntax.
3. Generic struct declarations parse and check (corpus 12-generics), so a
   corelib `struct Task<T>` is expressible. But generic method receivers still
   drain ZOM4125 (the prerequisite slice deliberately left those gates closed),
   so a corelib `fn join(self) -> i64` method on a generic type has no body
   lowering path.
4. Special-name recognition has a precedent: `.length` is recognized by
   string/array name matching in the body checker (body-checker.cc:3333),
   independent of any method declaration.
5. The core package uses an explicit per-file source list
   (cmake/utils/core-library.cmake) and the test core library duplicates every
   core source inline (core-library-test-fixture.h), so adding a core file
   changes production cmake, the distribution install lists, and the test
   fixture together.
6. The concrete negative marker `impl !Copy for Task<i64>;` needs a real
   `Task<i64>` nominal to target; its marker fact then flows through the
   existing coherence/`MarkerProofNegative` path with no new marker machinery.

Options:

- A. Full corelib `struct Task<T>` with a declared `fn join(self) -> i64`
  method. Rejected for this slice: generic method body lowering is the exact
  ZOM4125 wall the prerequisite kept closed, so `join` cannot be an ordinary
  declared method without first opening the generic-method rail (a separate,
  larger slice with its own IR surface).
- B. Corelib `struct Task<T>` carrying only the TCB field, with `join`
  recognized as a compiler intrinsic by name. This introduces a corelib public
  type (new core file, cmake, install lists, test fixture, prelude export) but
  keeps `join` out of the generic-method rail. It splits ownership of the
  handle contract across a core declaration and a compiler special case.
- C. Fully compiler-owned `Task<i64>` for this slice: the checker synthesizes
  the nominal identity and treats `spawn` as a value-producing intrinsic and
  `task.join()` as an intrinsic recognized by name (same mechanism class as the
  existing `.length` special name and `PrimitiveCallable`), with the
  non-Copy/Linear property assigned through the marker authority rather than a
  user-written impl. No corelib file, cmake core list, install list, or prelude
  change; the corelib public surface is untouched. When RFC 0062 lands generic
  marker grammar and the generic-method rail opens, the intrinsic is replaced by
  a real corelib `Task<T>` plus a declared `join` in one no-shim change,
  exactly matching how the concrete `impl !Copy` interim is already scheduled
  for replacement.

Recommendation: option C. It is the only path that (a) changes no shared
corelib contract, honoring the standing instruction to stop before touching the
corelib public surface, (b) does not depend on the closed generic-method wall,
and (c) keeps the eventual RFC 0062 migration a clean replacement rather than a
compatibility layer. The cost is a new compiler-recognized nominal and a named
intrinsic, both of which have in-tree mechanism precedent even though no
built-in nominal does yet; that novelty is the review focus below. This decision
is escalated because option B would alter the corelib public surface.

### Checker mechanics (options B/C share this once the type exists)

- Surface admission stops rejecting `SpawnExpression`
  (surface-admission.cc:1076-1078); `SuspendStatement` stays rejected because it
  has no producer in this slice. ZOM4095 gains a checker-side emitter via a new
  `CHECKER_ERROR(ConcurrencySemanticsUnavailable)` projected to the existing
  DiagID, keeping one headline; each failed whitelist condition is a new note
  with its format arguments (headline stays 0-arg).
- Two new node-keyed fact families `CheckedFactGroup::Spawn = 0x17` and
  `Join = 0x18`, each a `SpawnFactMap`/`JoinFactMap`, wired through the full
  codec/verifier checklist (checked-facts.h aggregate, groups, accessors;
  checked-facts.cc encoder nodeFact cases, write/match/sort/frame, validate
  records, additional-fact gates, typed validation). Produce/verify symmetry is
  mandatory: one encoder used in both passes.
- A new `BodyProductionKind::Spawn` and a Join carve-out for the
  `task.join()` call node (it parses as CallExpression over MemberExpression;
  the requirement inventory must emit a Join requirement, not a Call
  requirement, mirroring the enum-construction carve-out).
- Admission arm enforces the RFC whitelist: non-capturing same-module callee
  (directCallShape / closureValueShape empty-environment), 0/1 argument and
  return exactly I64, no block body, no modifiers/priority; every failure is
  ZOM4095 + condition note. Cross-module, capturing, wrong width, multi-arg,
  block-body, and modifier shapes keep draining.
- Join-once obligation is a new checker-local syntactic block walk (no CFG and
  no MIR dominance import): each spawn task local must have exactly one
  dominating `join` before its enclosing block ends; missing or repeated join is
  ZOM4095. Only the `let task = spawn ...; task.join();` local pair is admitted;
  handle as parameter/return/field or cross-scope move keeps draining.

### Open review questions

1. Confirm option C (compiler-owned Task intrinsic, no corelib change) over
   option B (corelib type + intrinsic join). This gates whether any corelib
   public surface changes.
2. For option C, where should the synthesized `Task<i64>` nominal identity be
   minted so the existing identity authority and semantic type store still
   canonicalize it through the normal path (no parallel type system)?
3. Is the join-once syntactic block walk sufficient for the straight-line
   `let/join` pair in this slice, with conditional/dominating joins explicitly
   deferred and drained, rather than introducing CFG machinery now?

### Decision D273: option C approved with four binding conditions (2026-11-16)

TechLead approved the compiler-owned `Task<i64>` intrinsic (option C), zero
corelib change. Rationale recorded: both B and C are transitional until RFC
0062's real corelib `Task<T>` + declared join; C concentrates all debt in one
compiler place that deletes cleanly, whereas B changes the public type surface
now and still needs a compiler special case, forcing two deletions. The
precedent class is a language built-in used before the language can express the
capability (Go `chan` before it was a real type). Four conditions are binding:

1. Temporary, removable, audited. The RFC body (implementation plan item 7 and
   the extended follow-up 6) now registers the compiler-owned nominal, spawn
   intrinsic, and name-recognized join as temporary, with the removal milestone
   pinned to RFC 0062. The RFC 0062 change must in one no-shim step: replace the
   concrete `impl !Copy for Task<i64>` with generic/conditional marker grammar,
   delete the checker-synthesized nominal identity and the join name entry, and
   sink both into a corelib `Task<T>` with a declared `fn join(self) -> i64`.
2. No general name-recognized nominal facility. The built-in enters through one
   dedicated registry entry (a single fixed table mapping the `Task` nominal and
   the `join`/`spawn` names to their compiler meanings), clearly commented as
   the RFC 0060 temporary intrinsic. There is no user-facing extension point, no
   attribute, and no open-ended name table; adding another built-in requires a
   new explicit registry row and its own RFC. The checker recognizes `join`
   only on the registered task nominal, never as a generic method-name rule.
3. Wire format matches the end state. The `Spawn = 0x17` / `Join = 0x18` fact
   groups and their canonical records are shaped around the stable semantics
   (spawn node, callee identity, 0/1 i64 argument, i64 handle/result; join node,
   consumed task local, spawn back-reference, obligation), not around the
   temporary intrinsic plumbing. RFC 0062 then swaps the producer from
   synthesized intrinsic to corelib-backed facts without touching the codec,
   verifier, or the revision framing; no compatibility discriminant is added.
4. Diagnostic quality. ZOM4095 keeps one headline but every rejection carries a
   note naming the real failed condition, with no generic unsupported
   catch-all: distinct notes for capturing callee, non-i64 argument/result,
   wrong arity, block body, modifier/priority, cross-module callee, non-task
   join target, missing join, and repeated join. The join-once notes point at
   the specific task local and the missing/duplicate join site.

### Single intrinsic registry (condition 2) sketch

A small file-local table in the body checker, one row, no public header surface:

- nominal key: the synthesized `Task<i64>` definition identity and its interned
  semantic type, minted once through the existing identity authority and
  semantic type store so canonicalization and the type store stay the single
  source of truth (review question 2: no parallel type system).
- spawn name/keyword: `spawn`, recognized only as the existing
  `SpawnExpression` production.
- join name: literal `join`, recognized only when the receiver type is the
  registered task nominal; any other `x.join()` follows the ordinary (and still
  draining) method path unchanged.

The registry is the only place these names are special-cased; the whitelist and
obligation logic consume its outputs but contain no name literals themselves.

### Fact wire shape (condition 3)

`CheckedSpawnFact { node; callable DefId; argument: Maybe<NodeId> with i64 type;
handleType (Task<i64); resultType (i64); sourceSpan }` and
`CheckedJoinFact { node; taskLocal OwnerLocalBindingId; spawnNode back-reference;
obligation enum (Required/Joined); sourceSpan }`. Both node-keyed, riding the
existing node-requirement rail. The spawn back-reference makes the join-once
pairing a verifiable cross-fact rule in `validateCrossFactRules` while keeping
each fact self-describing; the same fields serve the RFC 0062 corelib-backed
producer unchanged.

### Decision D274: D273 option C withdrawn; declaration-level channel moved to RFC 0066 (2026-11-16)

TechLead withdrew D273's option C (compiler-owned synthetic `Task<i64>`, zero
corelib change). The withdrawal is based on two hard blockers independently
verified against source during review:

1. The body checker holds a const `CheckerIdentityAuthority`; only binder
   materialization and the driver mint DefIds, and the semantic type store
   rejects unknown DefIds. A synthetic nominal cannot be born in the checker.
2. The marker authority exposes no subject-assignment API;
   `MarkerProofNegative` derives only from parsed `impl !Copy for T;`
   declarations. A synthetic nominal can never carry a non-Copy or Linear
   proof.

The architectural reason stands on top of both blockers: the compiler holding
a core-library type's identity while core cannot name it inverts ownership,
and the same special case would have to be repeated per RFC 0063 type.

Successor design: RFC 0066 (Declaration-Level Task Intrinsics And Generic
Handle Methods). Core declares `Task<T>` and the spawn/join operations in
`core/src/core/task.zom`; the compiler supplies bodies through a
declaration-level intrinsic channel selected by a closed role enum bound to a
DefId inside the trusted core crate identity, never by name recognition.

Retirement scope of the D273 artifacts below:

- The option-C decision and its four conditions, the condition-2 single
  intrinsic registry sketch, and the fact wire shape are retained in this
  tracker as the historical record; they are not normative.
- The condition-3 fact wire shape (`Spawn = 0x17` / `Join = 0x18`) is carried
  forward unchanged into RFC 0066 slice G3.
- The synthesized-nominal and name-recognized join deletion previously pinned
  to an "RFC 0062 transition" is re-owned by RFC 0066 (slice G4 and its
  step-6 corelib landing). RFC 0062 retains only the generic/conditional
  marker grammar replacement for the concrete `impl !Copy for Task<i64>;`.
- No production code implementing option C exists on the branch, so the
  withdrawal requires no code removal.
