# RFC 0066 G3c/G3d Implementation Handoff

Status: implementation handoff, not an RFC. Companion to
`docs/rfc/0066-declaration-level-task-intrinsics.md` (ACCEPTED) and
`docs/rfc/tracking/0066-declaration-level-task-intrinsics-review.md`.

Line numbers below are accurate at commit `e8e30b90`; when they drift, use the
named symbol as the stable anchor.

## Current committed state

- `3ec53259` G3a: `Spawn` (0x17) / `Join` (0x18) node-keyed checked-fact groups
  with full codec produce/verify symmetry, inventory 22 -> 24 families, and the
  `buildTaskIntrinsicFacts` producer skeleton.
- `e8e30b90` G3b: `ZOM4138 IntrinsicRoleSignatureMismatch` role contract
  matcher in the signature stage. Working tree is clean at this commit.

What is NOT done: the body-stage whitelist source rejection (the producer
skeleton currently fails closed as an invariant), the new spawn rejection note,
and the G3d HIR inter-slice guard.

## Remaining work, in three slices

### Slice 1 — same-module producer test harness + positive Spawn/Join facts

A full-session test cannot observe these facts: `CompilerSession::checkSources`
returns early once HIR rejects the body-less intrinsic callee (the
`stagedCheckedEvidence.size() != checkerModules.size() ... hasErrors()` check in
`compiler/driver/session/compiler-session.cc`), and the staged repository is
moved to `impl->checkedFactsRepository` only after HIR/MIR succeed at
`compiler/driver/session/compiler-session.cc:4237`
(`impl->checkedFactsRepository = zc::mv(stagedCheckedFactsRepository)`).
Drive `BodyChecker` directly instead; do not route through HIR.

Extend the existing body-checker fixture in
`tests/unittests/compiler/checker/body/generic-nominal-instantiation-test.cc`:

- Constructor `GenericNominalFixture(zc::StringPtr sourceText)` at line 216; add
  an optional `zc::Maybe<driver::CoreSourceInput> extraCore = zc::none`
  parameter and install it next to the existing core install at line 226
  (`driver::core_library_test::installCoreSources(session)`), mirroring
  `core_library_test::coreSourceInputs()` in
  `tests/unittests/compiler/driver/core/core-library-test-fixture.h:25`
  (`struct CoreSourceInput` is declared in
  `compiler/driver/session/compiler-session.h:135`).
- All eight downstream call sites use the single member
  `identity::ModuleId userModule;` at line 548 via `boundModule()`. Change only
  its assignment at line 263
  (`userModule = driver::core_library_test::soleUserBoundModule(identities).module();`):
  when a core target is requested, select that module from
  `identities.modules()` instead of the sole user module.
- Match the target module by canonical name through
  `CheckerIdentityAuthority::module(...)`
  (`compiler/checker/checker-identity-authority.h:53`) and
  `ModuleKey::path()` last segment (`compiler/identity/key/source-key.h:160`),
  additionally confirming the crate is the Toolchain/Core component. The
  default (no extra core) path must keep targeting the user module so the 12
  existing tests are untouched.

Core source template (declarations and the calling function in the SAME module;
no `export`):

```
module task;

class Task<T> { handle: i64, }

#[zom::intrinsic(role = task_spawn)]
fn __zom_task_spawn(entry: fn(i64) -> i64, argument: i64) -> Task<i64>;
#[zom::intrinsic(role = task_join)]
fn __zom_task_join(handle: i64) -> i64;

fn compute(x: i64) -> i64 { return x * 2; }
fn run() -> i64 {
  let task: Task<i64> = __zom_task_spawn(compute, 21);
  let answer: i64 = __zom_task_join(/* handle expression */);
  return answer;
}
```

Assert through `fixture.adoptVerifiedFacts()` that
`facts.taskSpawns().entries().size() == 1` and
`facts.taskJoins().entries().size() == 1`, and that the embedded
`argumentNode`/`handleNode` differ from the call node. The verifier already
rejects Spawn/Join facts without a matching requirement, so this proves a real
producer rather than a codec-only wire.

### Slice 2 — whitelist source rejection and note ZOM4147

`buildTaskIntrinsicFacts` at
`compiler/checker/body/body-checker.cc:9225` returns `bool`, and its only call
site at line 15417 converts `false` into a
`CheckerInvariantKind::MissingRequiredFact` invariant. Split the failure modes:

- Keep the invariant for genuinely malformed structure (missing tree node, no
  NodeType fact): these indicate a broken pipeline, not bad user source.
- Convert whitelist violations into a `ZOM4095` source rejection with a note,
  using the same lifecycle as `rejectJoinOnceViolations`
  (`compiler/checker/body/body-checker.cc`, symbol `rejectJoinOnceViolations`;
  Producer::Call + InvalidOperation recovery). The ZOM4095 verifier arm already
  accepts exactly `(Stage::Body, Producer::Call, Class::InvalidOperation)` in
  `compiler/checker/inference/checked-facts.cc`, so no verifier change is
  needed for the head diagnostic.

Relevant existing helpers (reuse, do not re-implement):

- i64 carrier test: `isI64Type` at `body-checker.cc:9213`.
- Local-only role resolution: `callableIntrinsicRole` at
  `body-checker.cc:418`, called from the producer at line 9253 and the
  inventory at line 10112. It reads only `input.signatureFacts` by design.
- Non-capturing entry: test the entry closure against
  `input.requirements.captureRequirements()` exactly as the closure shape
  resolver does at `body-checker.cc:5764` (a present requirement means the
  entry references an enclosing local and must be rejected).
- Same-module entry: the resolved entry `DefId` must belong to the current
  module; a cross-module entry is rejected. Because intrinsics cannot be
  exported, a cross-module call by name is already unreachable, so this is a
  defense-in-depth check rather than the primary gate.
- No `unsafe` block in the spawned body: walk the entry function's subtree for
  `ast::SyntaxKind::UnsafeBlock`/unsafe markers before admitting.
- A wrong-width call argument remains an ordinary `ZOM4009` type mismatch
  (the existing call argument conformance runs first); do not emit the task
  note for it.

New note code ZOM4147 (next free code after `ZOM4146` at
`compiler/diagnostics/defs/diagnostics-checker.def:281`). Touch all of:

1. `compiler/diagnostics/defs/diagnostics-checker.def` — add the `kNote`
   `DIAG(4147, ...)` next to the 4140/4142-4146 task notes.
2. `compiler/checker/checker-source-diagnostics.def` — add the matching
   `CHECKER_NOTE(...)` line (the X-macro that generates `CheckerNoteId`;
   existing task notes are at lines 81-85).
3. `scripts/check-checker-architecture.py:1022` — extend the note partition
   expression `... code == 4140 or 4142 <= code <= 4146` to include 4147, and
   add the row to the `ACCEPTED_CHECKER_DIAGNOSTICS` table (the ordered
   full-sequence compare).
4. The new note is emitted, so it must be asserted by a test (the diagnostic
   coverage gate at `scripts/check-diagnostic-coverage.py --check` fails on an
   emitted-but-unasserted diagnostic). Do NOT add it to
   `tests/coverage/diagnostic-reservations.json`; reservations are only for
   codes with no producer.

Add one negative ztest per rejected whitelist condition through the
`runVerifiedSourceRejection()` fixture helper, asserting the single
`ZOM4095` failure plus the ZOM4147 note id.

### Slice 3 (RFC R7, the G3d guard) — HIR ZOM4099 drain

In `compiler/hir/hir-module.cc`, the direct-call builder resolves the callee's
`SemanticSignature` from
`candidate.impl->checkedModule.localSignatureFacts().signatures()` (one such
resolution is around line 3862; the same local-facts access appears at lines
1375, 3531, 4023, 6978). Immediately after the callee `CallableSignature` is in
hand, if its `intrinsic` field is not `zc::none`, return
`rejectHirCapability<VerifiedHirModule>(..., ir::IrFailureKind::UnsupportedSourceConstruct, ...)`
(helper declared in `compiler/hir/hir-internal.h:125`; an existing call shape
is at `compiler/hir/hir-module.cc:7393`). This makes every intrinsic callee
drain ZOM4099 at HIR until G4 supplies the task nodes; G4 deletes this guard.
Pin the drain with a lit/diagnostics test for both the spawn and join call
shapes.

## Full gate order (G3 batch boundary)

G3 is a cross-layer/checked-fact slice, so it carries the full shared-change
gate from `docs/dev/engineering-efficiency.md`, run once at the end, never per
slice:

1. `cmake --build --preset sanitizer` clean.
2. Full `ctest --preset default` (the 322-test suite; do not rely on directed
   binaries alone for the boundary).
3. `bash scripts/run-repo-lint.sh` (includes the checker architecture,
   diagnostic coverage, English-only, and identity architecture gates).
4. Corpus parity via `scripts/check-ir-parity.py` — one `--record` pass then a
   `--check` pass on both the process channel and the IR
   (`--dump-hir`/`--dump-mir`) channel. Never re-record twice in one slice;
   back up `tests/coverage/*.json` snapshots first, per the G0e precedent.
5. Re-aim the `tests/integration/core-library/reject-spawn-consumer` sentinel
   if its drain layer moves, rather than deleting it.

## Do not do (the rejected D-324 path)

The following was implemented in a concurrent worktree and explicitly rejected
by TechLead D-324 because it contradicts the ACCEPTED RFC text. Do not
reintroduce it:

- Do NOT make `__zom_task_spawn` return a bare `i64`. RFC 0066 lines 196-199
  fix the return type as the nominal `Task<i64>`; `i64` is only the G4
  runtime/symbol-layer ABI, never the core declaration type. The G3b matcher
  in `intrinsicRoleContractMatches` enforces the nominal handle and must stay.
- Do NOT `export` the intrinsic functions or call them by name from a user
  module. RFC 0066 lines 196-197: no export makes them reachable by name
  outside the core package; the public surface is a wrapper plus the later
  `spawn` keyword, not a direct import.
- Do NOT add cross-module intrinsic role resolution. The removed helpers
  `resolveCallableIntrinsicRole` / `intrinsicRoleOf` and the
  `BodyFactRequirementInventoryBuildInput::importedSignatures` field must not
  come back. Intrinsic role selection is local-only through
  `callableIntrinsicRole(input.signatureFacts, ...)`. The generic
  `input.importedSignatures` used by marker proof, ordinary call shapes, and
  revision framing is pre-G3 infrastructure and is unrelated — leave it alone.
- Do NOT widen the carrier beyond i64, and do not relax the G3b signature
  contract to make a failing fixture compile. Align the fixture to the
  contract, never the reverse. An ACCEPTED RFC changes only via amendment.

## Known risks

- Shared fixture blast radius. `GenericNominalFixture` is used by all 12 tests
  in `generic-nominal-instantiation-test.cc` (the G2 Move-self and G2b
  join-once suites). The parameterization must be additive with the default
  path byte-identical; re-run that binary and expect 12/12 plus the new
  task-fact tests. Any change to the constructor signature ripples into every
  construction site in that file.
- Core-first build ordering. A fixture that adds a core module changes the
  module count and build order; the signature/marker/coherence loop already
  iterates every module in `identities.modules()`, but the
  `userModuleIndex` selection (currently a single unique user module) must keep
  resolving when an extra core module is present.
- Note-code partition. Forgetting the
  `scripts/check-checker-architecture.py` ordered-table or partition update
  fails the build-free gate with a sequence-mismatch error that is easy to
  misread; update both the table row and line 1022 together.
- HIR guard ordering. Placing the R7 guard at the wrong call site can reject
  ordinary (non-intrinsic) direct calls. Gate strictly on the resolved callee
  signature's `intrinsic` field, never on the call shape alone.
- Full-corpus parity cost. The end-of-slice parity run is roughly a 25-minute
  job and the checked-fact frame digest already moved once in G3a; expect the
  snapshot refresh to attribute changes only to the new fact groups and the
  HIR drain status, with every other channel byte-stable.
