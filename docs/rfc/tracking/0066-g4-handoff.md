# RFC 0066 G4 Implementation Handoff

Status: implementation handoff, not an RFC. Companion to
`docs/rfc/0066-declaration-level-task-intrinsics.md` (ACCEPTED) and
`docs/rfc/0060-concurrent-task-spawn-runtime.md` (the authoritative task IR
contracts). G3 is closed at `eb44b83e`; this document owns G4.

G4 is implementation-plan step 5: task IR lowering, mono arms, and native
evidence. Step 6 (landing `core/src/core/task.zom` in the real core
distribution, the distribution digest, and the RFC 0060 reconciliation) is a
separate change family and is explicitly out of scope here.

## Hard prerequisites (re-verified against current source)

All tag slots are free and every forcing switch is no-default under
`-Wall -Wextra -Werror` (`cmake/utils/common.cmake`), so a missing arm is a
compile error, not silent drift.

- `mir::MirTerminatorKind` (`compiler/mir/built-mir.h:516`) ends at
  `CodePointerCall = 0x07`; `TaskSpawn = 0x08` and `TaskJoin = 0x09` append.
- `lir::TerminatorKind` (`compiler/lir/lir-module.h:117`) ends at
  `ReturnFloat = 0x0b`; `ExternCall = 0x0c` appends. The
  `lir::StatementKind` value 0x0c is an unrelated enum.
- `LirVerificationFaultKind` (`compiler/lir/verify/lir-verifier.h:29`) ends
  at `FunctionSymbolOrdinalOutOfRange = 0x12`;
  `ExternSymbolNotInRuntimeDomain = 0x13` appends.
- `TranslationFaultKind` (`compiler/lir/verify/translation-validator.h:40`)
  ends at `CallCalleeMismatch = 0x09`;
  `ExternCallContractMismatch = 0x0a` appends.
- The freestanding runtime already publishes the two `extern "C"` symbols in
  the fixed `__zom_` domain (`runtime/task/task.h:84-99`):
  `int64_t __zom_task_spawn(TaskEntryThunk entry, int64_t argument)` and
  `int64_t __zom_task_join(int64_t taskHandle)`. `TaskEntryThunk` is
  `int64_t (*)(int64_t)`. The handle is the TCB address carried in an i64.
- The LLVM translator (`compiler/backend/llvm/llvm-translator.cc:274-286`)
  only creates ExternalLinkage function definitions that all later receive
  bodies; the lazy extern declaration path is genuinely new.
- `MirRvalueKind::FunctionAddress = 0x08` already exists
  (`compiler/mir/built-mir.h:242`, `MirFunctionAddressRvalue`); the entry
  thunk pointer reuses the function-address rvalue and its LIR
  `FunctionSymbolAddr` statement rather than a parallel mechanism.

## Authoritative node contracts (RFC 0060, not re-litigated here)

Three-layer rule at every layer: the checker owns admission and the join
obligation, builders consume facts as capability gates, verifiers do only
local fact cross-checks. A fact mismatch is an `IrInvariantRejected`
incident; a user-rejected shape stays the checker's ZOM4095. No verifier
re-derives the whitelist or dominance.

- HIR `HirTaskSpawnExpression`: spawn-fact ordinal, the admitted callable
  reference, at most one i64 argument, and the `Task<i64>` type.
  HIR `HirTaskJoinExpression`: join-fact ordinal, the consumed task local,
  and the unwrapped i64. The HIR verifier only checks the carried fact
  exists in the frozen checker facts and matches the payload.
- MIR `TaskSpawn`/`TaskJoin` are terminators with destinations, following
  the call terminator family. TaskSpawn declares the Linear user local and
  sets up the argument; TaskJoin consumes it and yields the scalar result.
- LIR `ExternCall` carries a terminator-local `zc::String` runtime symbol
  (no module-level extern symbol table), a destination ordinal, argument
  ordinals, explicit parameter and return carriers, and the normal successor
  block. `__zom_task_spawn` always takes two words (thunk pointer, user
  argument; a zero-argument callable still passes a zero second word) and
  `__zom_task_join` takes one. Both stay inside the unchanged
  `kMaxCallArguments = 3`.
- Every carrier in this slice is i64 (thunk pointer and TCB pointer
  included); no cast/ext/trunc statement is needed. Width widening is a
  later slice with its own LIR cast statement.
- The entry thunk is a complete MIR function with a real synthetic
  definition identity minted at binder time through the anonymous-definition
  (closure) inventory rail; there is no later DefId minting API.
  `lir::Function` gains a linkage field so the thunk emits private linkage;
  every other function keeps external linkage.

## Slice plan

Each slice is red-test first, directed gate only during iteration, one
atomic Conventional Commit. The full gate runs once at the G4 boundary.

### G4-1 HIR task nodes and R7 guard removal

- Add `HirTaskSpawnExpression` / `HirTaskJoinExpression` structs in
  `compiler/hir/hir-module.h` and two typed pools on the candidate and
  `VerifiedHirModule` (mirror the `calls()` pool: accessor, Impl field,
  verifier friendship).
- Add task body variants to the `PendingFunctionShape` OneOf
  (`compiler/hir/build/hir-pending.h`) plus their pending structs, a
  classifier branch in `hir-builder.cc`, and lower functions following the
  `lower-expr-call.h` pattern.
- Cross-check in the HIR verifier (`compiler/hir/hir-module.cc`) via
  `factIndex(facts.taskSpawns(), node)` / `factIndex(facts.taskJoins(),
  node)`; never re-derive admission.
- Delete the R7 guard at `compiler/hir/build/hir-builder.cc`. MIR does not
  yet accept the terminators, so a pin test proves the HIR module verifies
  while the next layer still fails closed.
- Red->green tests: convert the two G3d guard ztests in
  `tests/unittests/compiler/checker/body/generic-nominal-instantiation-test.cc`
  from capability-rejection assertions to task-pool assertions on the
  verified HIR module.

#### G4-1 implementation record (landed)

- Both task nodes occupy a fixed seven-node source-preorder stride
  (function, block, local, task node, operand, return, result), enforced
  identically by the lowering helpers and the verifier arm.
- Detection on both the builder and verifier rails is fact-driven from the
  checker task facts plus `enclosingExecutableDefinition`, not from the
  generic shape probe. The sequential classifier
  (`routeToSequential`) strips `localInitializer`/`localPattern` from the
  spawn shape, so a shape-keyed verifier entry never fires for spawn.
  Both rails call one shared helper, `ownedTaskCallNode`
  (`hir-internal.cc`), which is the definition-level chokepoint that keeps
  the two detection paths from diverging.
- `letPatternForInitializer` (`hir-internal.cc`) recovers the binding
  pattern directly from the AST. Block statements may be wrapped in
  `StatementListItem`; the helper unwraps through the shared
  `statementItem` utility first, matching `localDeclarator`.
- Position admission is split across two layers. Some non-initializer
  positions (a join nested inside another expression) are rejected by the
  checker as ZOM4099 and publish no task fact. Other positions still verify
  at the checker (a bare return-position task call classifies as an ordinary
  direct-call shape), so the HIR residual task-fact guard is a
  production-reachable load-bearing drain, not defense in depth: it is the
  only rail that stops such a call pooling as an ordinary direct call. It is
  pinned by `ReturnPositionJoinDrainsAsCapabilityRejection`; the checker-side
  boundary is pinned separately by `NestedJoinIsRejectedAtBodyAdmission`.
- Body-less intrinsic definitions are skipped at the top of the builder
  function loop so they never enter the shape classifier.
- MIR keeps a fail-closed pre-checksum gate in `built-mir.cc`: a
  task-bearing verified HIR module is rejected as
  `UnsupportedSourceConstruct` during `MirConstruction` before the
  node-balance checksum, which would otherwise misclassify it as
  `InputRevisionMismatch`. Pinned by `MirBuilderRejectsTaskHirAsCapabilityDrain`.
- The `HirNodeKind::TaskSpawn`/`TaskJoin` resolver enumerators were moved
  to G4-2: with the MIR gate ahead of every `lookupHirNodeKind` consumer
  they would be dead surface in G4-1. They land in G4-2 with the recursive
  builder arms that first consume them.
- Failure classes follow the three-layer rule. Only a broken cross-layer
  fact (a call fact on a non-callable signature, a missing signature root,
  a parameter id with no registry row) is an `InvalidFact` invariant.
  Every admitted source shape outside the task lowering contract drains as
  `UnsupportedSourceConstruct` (ZOM4099): method/receiver/raises/ABI owners,
  non-literal spawn arguments or trailing returns, and a second task fact in
  one function. Pinned by four HIR capability-drain ztests covering the
  method owner, non-literal argument, return-position, and two-fact shapes.
  Two more admission boundaries are owned by the checker and pinned
  separately: a nested-expression join drains as ZOM4099 and a
  local-handle join drains as ZOM4125 (the direct-call argument carrier
  admits only parameters and i32/bool owner locals), neither publishing a
  task fact. Two stride ztests pin multi-function ordinal continuity and
  the declaration-count base offset.

### G4-2 MIR TaskSpawn/TaskJoin (0x08/0x09), codec, ownership, mono

- G4-1 follow-up: the join handle parameter reference currently takes its
  type from `TaskJoinFact::resultType`. Under the i64-only role contract
  this equals the parameter's declared type, but when handle width is
  widened the reference should carry the parameter signature's own declared
  type. Revisit with the terminator work.
- Add the `HirNodeKind::TaskSpawn` / `TaskJoin` enumerators and pool arms in
  `compiler/mir/build/hir-node-resolver.{h,cc}`, deferred from G4-1. They
  must land in the same change as the recursive builder arms that first
  consume them, never as standalone dead surface.
- Add `MirTaskSpawnTerminator` / `MirTaskJoinTerminator` payloads, extend
  the `MirTerminator` OneOf (`built-mir.h:715`), factories, accessors,
  private constructors, and the open if-chains in `built-mir.cc` for
  `clone()` (664), `kind()` (714), and the payload getters. These if-chains
  have no default: an unhandled kind silently clones/encodes as Return, so
  explicit arms are mandatory.
- Add explicit arms to the encode-only terminator codec
  `encodeTerminator` (`built-mir.cc:1138`); there is no decoder, verification
  is re-encode equality.
- HIR->MIR emission in `compiler/mir/build/` (the `kStrategyTable` at
  `mir-builder.cc:8405` and the recursive builder), emitting through
  `MirFnCtx::terminateBlock`.
- Compile-time forced exhaustive switches (missing arm breaks the build):
  `mono/instance-cloner.cc:227` (`substituteTerminator`) and `:415`
  (`forEachTerminatorTypeSlot`); `ownership/overlay/ownership-event-overlay.cc:1859`
  (`terminatorHasRawPointerDereference`); `lir/verify/translation-validator.cc:2602`.
- Fail-closed ownership if-chains that currently reject an unknown kind and
  need an explicit TaskJoin-as-Linear-consumption arm or explicit exemption:
  `ownership/facts/flow-subset.cc:42,66`, `flow.cc:314,392`,
  `init.cc:775,870`, and the overlay builder/verifier tails at
  `ownership-event-overlay.cc:2376` and `:2871`. The independent walkers
  `borrow-source, paths, region-membership, resources, loans, refs,
  drop-elaborated-mir` get explicit arms by policy (they skip unknown kinds
  silently otherwise). TaskJoin is the single Linear consumption of the task
  local; never a defaulted fallthrough.
- MIR builder/verifier/mono ztests plus a canonical byte-oracle extension in
  `tests/unittests/compiler/mir/built-mir-test.cc`.

#### G4-2 implementation record (landed)

- Terminator surface: `TaskSpawn = 0x08` / `TaskJoin = 0x09` in the closed
  `MirTerminatorKind` enum; `MirTaskSpawnTerminator` (entry identity, argument,
  destination, normal target) and `MirTaskJoinTerminator` (handle, destination,
  normal target) extend the `MirTerminator` OneOf to nine variants. Static
  factories, const accessors, and private constructors follow the existing
  payload convention, with explicit arms in `clone()`, `kind()`, and every
  payload getter. Those if-chains have no default: a missing arm would silently
  clone or re-encode the terminator as Return.
- Codec: explicit `encodeTerminator` arms. Spawn encodes callee identity,
  argument operand, destination place, and a uint32 normal target; join encodes
  handle operand, destination place, and uint32 target. There is still no
  decoder; verification remains re-encode equality, and the byte-oracle ztests
  pin the 0x08/0x09 tags in the canonical record.
- Recursive builder emission: a `PendingTask` is recorded on the `LocalBinding`
  whose initializer is a task node. The binding emits `StorageLive` only and
  skips the assign, because the terminator writes the destination on its normal
  edge. The trailing Return splits the entry block at `peekBlockIdAt(0)`,
  emits the terminator through `MirFnCtx::terminateBlock`, and opens the
  continuation block with `beginBlock`. Spawn carries
  `MirCallableIdentity::source(entryCallee)` and a `Constant` lowered from the
  literal argument; the join handle is exactly one `MirOperand::Move` over the
  handle parameter local ordinal (`paramIndex + 1 + isMethod`), the single
  Linear consumption of the task local. A tail guard fails closed when a
  pending task was not consumed by a Return.
- Checksum: recursive-builder functions bypass the `kStrategyTable` node-balance
  checksum. A spawn contributes two literals (argument plus trailing return)
  against one function slot; the return literal pairs with the slot like an
  ordinary scalar return, but the argument literal has no left-hand counterpart
  because the terminator is not a counted HIR value node. `lhsChecksum`
  therefore credits `taskSpawnArgumentLiteralBalance =
  hirModule.taskSpawns().size()`. Join balances without a correction. The G4-1
  pre-checksum task gate is deleted: its contract is now the real lowering,
  while every unsupported admitted task shape still drains ZOM4099 through the
  existing capability rails.
- MIR verifier arms in `built-mir.cc`: `validateTerminatorTargets`, the
  initialization-lattice walk (back-edge scan, predecessor construction, and
  worklist enqueue for the two-block shape), structural reachability target
  registration, and liveness `checkOperand`/`checkPlace`.
- Monomorphization: `substituteTerminator` clones the entry identity, operands,
  and destinations for both kinds; `forEachTerminatorTypeSlot` visits the spawn
  argument plus destination and the join handle plus destination. Both are
  compile-time exhaustive switches, so a missed arm breaks the build.
- LIR boundary stays fail-closed: the `translation-validator.cc` no-default
  switch gains TaskSpawn/TaskJoin arms that fault `EffectMismatch` until G4-3.
  `mir-to-lir.cc` keeps its default-that-returns-none, so no LIR production
  behavior changes in this slice.
- Ownership walker arm checklist (every walker gets an explicit arm; no default
  fallthrough):
  - `flow-subset.cc`: terminator admission and normal-edge successor
    registration for both kinds.
  - `flow.cc`: `chainEdge` arms for both kinds.
  - `init.cc`: spawn applies the Constant argument and initializes the
    destination; join applies the Move handle through `applyOperand` and then
    initializes the destination.
  - `paths.cc`: operand and destination projection chain walks for both.
  - `borrow-source.cc`: last-use handling plus TaskJoin move-out-of-borrow
    recognition.
  - `region-membership.cc`: explicit arms for both kinds.
  - `resources.cc`: TaskJoin records `LinearConsumptionKind::ConsumingCall`,
    the unique Linear consumption point of the task local; spawn has no Move
    operand.
  - `loans.cc`: task terminators take the no-activation edge.
  - `refs.cc`: no arm needed; its only terminator predicate is positive and
    Return-only (`refs.cc:208`), so task terminators never match it.
  - `drop-elaborated-mir.cc`: no code arm needed; `normalReturnExitBlocks`
    positively collects Return exits, so the internal-edge contract comment is
    extended to name TaskSpawn/TaskJoin alongside Call/Goto/SwitchInt.
  - `ownership-event-overlay.cc`: exhaustive
    `terminatorHasRawPointerDereference` arms plus one shared file-scope
    `appendTaskTerminatorOverlay` helper (Source event with operand roles,
    Copy-only marker use, Commit `DestinationWrite` on the normal edge, then
    copy and Linear marker uses and the logical drop plan for the destination;
    no receiver activation). The helper is wired into both
    `projectCandidateFunctions` and `reconstructExpectedFunctions`, replacing
    the two fail-closed tails.
- G4-1 follow-up closed: the join handle reference now carries the parameter
  signature's own declared type. `hir-builder.cc` reads
  `handleEntry.record().position()`, requires an `Ordinary` position whose
  ordinal is in range of `taskCallable.parameters` (anything else is an
  `InvalidFact`), and uses `parameters[ordinal].type` instead of
  `joinFact.resultType`. The two are equivalent under the i64-only role
  contract; the reference stays correct when handle width is widened.
- Tests: `TaskJoinLowersToMirTaskJoinTerminator` and
  `TaskSpawnLowersToMirTaskSpawnTerminator` in
  `generic-nominal-instantiation-test.cc` pin the two-block shape, the Move
  handle, the Constant argument, the source callee identity, the destination
  type, and canonical byte records containing tags 0x09/0x08 (27 tests in the
  binary). `built-mir-test.cc` gains spawn field/clone-retention and join
  linear-move construction cases plus two production-captured canonical
  byte-oracles (a 1075-byte join record and a 992-byte spawn record, each with
  a framed preimage and sha256 digest asserted through the existing
  `expectOracle` harness) and two tag-mutation digest-sensitivity tests.
  `instance-fixpoint-test.cc` gains
  `MonoTaskTerminator.cloneTemplateFunctionPreservesTaskSpawnAndJoin`, asserting
  `countFunctionTypeCarriers` stability across the template clone (18 tests).
- Scope: no LIR, LLVM, or runtime production behavior changes. The only LIR
  edit is the validator's exhaustive fail-closed switch; ExternCall (0x0c),
  linkage, and the runtime symbols remain G4-3/G4-4 work.
- Coverage boundary: the task-bearing staged fixture stops at the Built MIR
  candidate, before the ownership overlay publication that the source-driven
  ownership fixtures run (those use the standard test core, which cannot
  declare task intrinsics). The new ownership walker arms are therefore proven
  by compile-time exhaustiveness, explicit (never defaulted) if-chain arms,
  identical helper wiring on the candidate and expected overlay rails, and a
  fully green ownership binary regression run; a task-shape end-to-end overlay
  exercise arrives when the full pipeline can publish task modules (G4-3/G4-4).

### G4-3 LIR ExternCall (0x0c), linkage, faults 0x13/0x0a

- Add the `ExternCall` payload to the `lir::Terminator` value type
  (`lir-module.h:485-666`): terminator-local symbol string, destination,
  argument ordinals, explicit parameter/return carriers, normal successor.
  No symbol field exists on Terminator today.
- Add a `linkage` field to `lir::Function` (currently every function is
  external by construction) and make the LLVM external emission read it.
- Add `ExternSymbolNotInRuntimeDomain = 0x13` to the LIR verifier
  (`lir-verifier.cc` switches at 95, 151, 544): reject an empty symbol or any
  symbol outside `__zom_`. Reuse `DanglingBlockTarget`, `CarrierMismatch`,
  and `TerminatorArity` for the other ExternCall checks.
- Add `ExternCallContractMismatch = 0x0a` to the translation validator and
  the MIR TaskSpawn/TaskJoin -> LIR ExternCall matching arm in the
  no-default bijection switch at `translation-validator.cc:2602`.
- MIR->LIR lowering arms in `compiler/lir/mir-to-lir.cc`; the general scalar
  translator switch at `:13350` has a fail-closed default that must be
  taught the new terminators.
- LIR builder/verifier ztests; fault ordinal space extends without collision.

#### G4-3 implementation record (landed)

- `TerminatorKind::ExternCall = 0x0c` and a `FunctionLinkage` enum
  (External default, Internal for the future entry thunk) are added.
  `Terminator::externCall` carries a terminator-local runtime symbol string,
  a destination ordinal, bounded argument operands, and explicit return and
  parameter carriers, reusing the existing Call/IndirectCall field layout
  plus one `zc::String` field. `Function` gains a `linkage` accessor and a
  `withLinkage` mover; `withSymbol` now preserves linkage.
- LIR verifier: `ExternSymbolNotInRuntimeDomain = 0x13` rejects an empty
  symbol or one outside the `__zom_` domain (`startsWith("__zom_")`), with
  explicit arms in all three terminator switches (declared target,
  reachability, arity/carrier). ExternCall reuses `DanglingBlockTarget`,
  `CarrierMismatch`, and `TerminatorArity` for its other contracts.
- Translation validator: `ExternCallContractMismatch = 0x0a`. TaskJoin has a
  full bijection arm (fixed `__zom_task_join` symbol, one Move handle slot,
  destination slot, normal edge). TaskSpawn stays fail-closed with the new
  fault pending the module-level spawn lowerer (see fork below).
- MIR->LIR: the general scalar translator lowers TaskJoin to ExternCall with
  no synthesized slot (the handle and answer are both declared MIR locals, so
  the dense one-to-one slot correspondence is preserved). TaskSpawn is not
  reachable from the single-function translator and keeps returning none.
- LLVM minimal read-side adaptation only: the exhaustive terminator switch
  gains an `ExternCall` `ZC_UNREACHABLE` arm; the supported-shape gate already
  rejects ExternCall functions before body emission. No lazy extern, thunk,
  or link work (all G4-4).
- Tests: ExternCall construction/cap and linkage module tests; five LIR
  structural-verifier tests (accept plus empty symbol, foreign-domain symbol,
  arity, and dangling target); three translation tests (TaskJoin accept,
  wrong-symbol contract fault, and a general-scalar end-to-end lowering that
  passes both verifiers). All seven LIR binaries green.

#### G4-3 open fork: TaskSpawn needs a module-level lowerer

The MIR `TaskSpawn.entry` is a `MirCallableIdentity` for the thunk, not an
operand, and there is no MIR local holding the thunk address. Emitting the
runtime call therefore needs (a) a synthesized LIR pointer slot (the
translator already has named synthesized-slot shape branches such as
`receiverFieldRead`, but no generic one), (b) a `FunctionSymbolAddr`
statement resolving the thunk's module-local function ordinal, which requires
a multi-function module lowerer rather than the single-function general
scalar translator, and (c) a production dispatch entry in `utils/zomc`.
That crosses the D-376 boundary (only `compiler/backend/llvm` may be touched
outside LIR, minimally), so it is reported rather than implemented. The
fail-closed path is clean and tested: the MIR->LIR default returns none and
the translation validator faults TaskSpawn as `ExternCallContractMismatch`.

### G4-4 LLVM lazy extern, entry thunk, link registration, NonScalarCarrier, native

#### G4-4 progress (landed)

- **Stage 1, LLVM lazy extern emission (commit 98298725):** a module-level
  symbol table lazily creates and deduplicates one external LLVM function per
  distinct ExternCall symbol, deriving its FunctionType from the terminator's
  explicit return/parameter carriers. The body emitter loads the arguments,
  invokes the extern, stores the integer result, and branches to the normal
  target. `isSupportedShape` admits ExternCall as a multi-block entry kind.
  No existing terminator semantics change; `verifyModule` stays mandatory.
  Red->green ztest asserts `declare i64 @__zom_task_join(i64)` and the call in
  verified IR (evidence /tmp/d376-g44-evidence).
- **NonScalarCarrier: no change needed.** `BodyPredicateWalker` already admits
  I64 (`instance-fixpoint.cc:287`), and the scalarized Task<i64> handle/answer
  are i64 slots, so they pass. The existing
  `MonoInstanceBody.acceptsI64ScalarCarrier` ztest already demonstrates this;
  the predicate is intentionally untouched (the handoff's preferred option).

#### G4-4 link registration (landed, commit 4a0f1c9f)

- `utils/zomc/CMakeLists.txt` adds a zomc dependency on the existing
  `zom-task-runtime` OBJECT target and exposes its path through the
  `ZOM_RUNTIME_TASK_OBJECT` compile definition. The OBJECT library has two
  translation units (`task.cc` and `trampoline-x86_64.S`), so
  `$<TARGET_OBJECTS:...>` expands to two paths and cannot populate one
  path-valued definition. A custom command folds both into a single
  relocatable ELF object with `ld -r` (`zom-task-runtime.merged.o`); the
  compiler-side reader and the link plan stay single-file exactly like the
  runtime entry object.
- `utils/zomc/zomc.cc` reads the merged object, extracts it as `task.o` into
  the run root, and adds it as a third link input. It joins `objectRecords`
  as an `ObjectArtifact`, not the `RuntimeObject` role the earlier draft
  named: `LinkPlanVerifier` normalizes `runtimeRecords` against the linker
  sysroot and rejects any path outside it, while the bundled object is
  extracted into the PID-keyed run root. `ObjectArtifact` is the entry
  object precedent and reaches the linker through the same snapshot channel.
  The inspection profile still requires the two exported symbols
  (`__zom_task_join` then `__zom_task_spawn`, strict ascending) and rejects
  unresolved `__zom_` references, so the runtime ABI remains enforced
  post-link. Builds without the task target keep the original two-object
  plan byte-for-byte behind the `ZOM_RUNTIME_TASK_OBJECT` guard.
- Red-first evidence under `/tmp/d376-g44-evidence`: omitting the task
  record (Red A) and renaming a required symbol (Red C) both fail at
  post-link inspection; a manual `ld` repro of Red A links cleanly with
  zero `__zom_task` symbols, localizing the rejection to
  `MissingRequiredSymbol`. Green gate: `native-run-cli`,
  `native-execution-cli`, and `object-emission-cli` all pass with JUnit
  failures=0.

#### G4-4 native evidence decision (Route 2 adopted)

G4-4 is closed with Route 2 as its evidence strategy. A CLI `zomc run`
task-source case is not a G4-4 gap: it is step-6 work gated on the real
`core/task.zom`, and G4-4 instead proves every layer below that missing
Core-branded source through three project-native rails:

1. In-process LLVM/LIR ztests covering extern emission, carriers, the
   synthesized thunk slot, and validator bijections.
2. The native CLI gate (`native-run-cli`, `native-execution-cli`,
   `object-emission-cli`), which always links `task.o` and enforces both
   runtime symbols post-link, so the snapshot-link-inspect-publish chain
   is exercised on every native run.
3. The six `task-runtime-integration` ztests linking the real
   `zom-task-runtime` object directly for physical spawn/join semantics.

Route 1 (a CMake test prefix with a test-only Core-branded task module)
is explicitly deferred to the step-6 family; its costs are recorded in
the resolved fork section below. Step 6 adds one ordinary consumer
package to `check-native-run.py` once the real module ships.

Boundary parity evidence for this decision (read-only `--check`,
baselines unchanged): both channel logs are 56 bytes containing
`corpus parity check passed (1189 sources byte-parallel)`.

- Process channel: `boundary-parity-process.log`, mtime 2026-11-19
  22:51:21 +0800 (14:51:21Z).
- IR channel: `boundary-parity-ir.log`, mtime 2026-11-19 23:41:08
  +0800 (15:41:08Z).

Evidence directory: `/tmp/d376-g44-evidence/`.

#### G4-4 task-spawn module lowering (landed)

- `MirToLirLowering::lowerTaskSpawnModule(caller, thunk, types)` emits a
  two-function LIR module. The caller gains one synthesized LIR pointer slot
  (highest ordinal, no MIR counterpart) populated by a `FunctionSymbolAddr`
  resolving the thunk's function ordinal, then an `ExternCall` to
  `__zom_task_spawn` with `[thunk pointer, constant argument]`; the i64 handle
  lands in the spawn destination. The thunk lowers independently as the second
  module function through the general scalar translator. The single-function
  translator still declines spawn.
- Translation validator gains a named `TaskSpawnExternCall` shape with a
  synthesized-slot SlotSet branch (the MIR locals map 1:1 to the leading LIR
  slots; the extra tail local must be an opaque pointer) and a per-block bypass
  validating the FunctionSymbolAddr/ExternCall contract. The generic
  terminator-switch spawn arm stays fail-closed for any non-shape presentation.
- LLVM end-to-end ztest proves the module emits `declare i64
  @__zom_task_spawn(ptr, i64)` and the call through the materialized thunk
  address. Red->green evidence under /tmp/d376-g44-evidence.

#### G4-4 plan closure

Every item on the original G4-4 checklist is now resolved:

- Lazy LLVM extern emission landed in commit 98298725 (see the progress
  section above).
- The entry thunk and its function-symbol address landed with the
  task-spawn module lowerer in commit b0c1ff9c.
- Link registration landed in commit 4a0f1c9f (see the link registration
  section above, including the ObjectArtifact-vs-RuntimeObject contract
  finding).
- NonScalarCarrier needed no change: `BodyPredicateWalker` already admits
  I64 and the scalarized Task<i64> slots are i64, demonstrated by the
  existing `acceptsI64ScalarCarrier` ztest.
- Native task evidence is settled by the Route 2 decision above: the
  CLI task-source case is step-6 scope, and the three Route 2 rails
  cover every layer G4-4 owns. See the resolved fork section for the
  full route comparison.

## Native test-fixture fork: resolved at G4-4 closure (Route 2)

This section records the fixture decision and the evidence behind it.
The fork is resolved: G4-4 adopted Route 2 and assigned Route 1 to the
step-6 family.

### Confirmed block

The production `zomc` discovers core only at `<exe>/../../share/zom/core`
(`utils/zomc/zomc.cc:859-903`) with no injection flag. Intrinsic
declarations are gated on the Toolchain/Core brand in two binder sites
(`compiler/binder/graph/module-resolution.cc:196` and `:569`), and the
checker signature rail reads the same brand
(`compiler/checker/facts/signature-facts.cc:172`). A user package
therefore cannot declare the task intrinsics, and no `core/task.zom`
exists today (`core/src/core/` contains only marker, math, ordering, and
prelude); the real module is step 6 and out of G4-4 scope. A CLI
`zomc run` task case needs both a Core-branded declaration and a
discoverable core prefix, so it cannot be built without a fixture
design decision below.

### Route 1: CMake test prefix with a test-only task module

Build a temporary prefix (compiler copy plus `share/zom/core`) carrying
a fixture task module under `tests/`, and drive the existing
`check-native-run.py` contract.

Costs:

- Core discovery is hard-coded to the executable-relative prefix, so the
  harness must assemble a full distribution tree per run and copy the
  compiler into it; no injection flag exists to shortcut this.
- The fixture module must carry a `ToolchainComponent::Core` brand to
  pass the two binder gates. A `tests/` source has no natural Core
  identity, so this needs either a new test-only branding channel in the
  identity/binder protected area or a fixture checked into the real core
  distribution (which would perturb the shipped digest and collide with
  the step-6 module).
- The harness is throwaway: step 6 replaces the fixture with the real
  `core/task.zom`, at which point a normal consumer package can drive
  the CLI with no special prefix.

### Route 2: in-process translator ztests (adopted)

Prove the lowering chain through the `llvm-translation-test` and LIR
validator patterns; defer the CLI exit-code case to the step-6 family.

Costs and coverage already landed:

- LLVM: `Task spawn module emits a thunk address and a verified runtime
  extern call` asserts the `declare i64 @__zom_task_spawn(ptr, i64)`
  text, the materialized thunk address, and the i64 carrier in verified
  IR; the lazy-extern tests cover `__zom_task_join`.
- LIR: five ztests cover the spawn module lowerer, synthesized thunk
  slot, validator bijection, wrong-symbol rejection, and single-function
  fail-closed behavior.
- Link and inspection integration is now exercised on every native run:
  commit 4a0f1c9f links `task.o` and requires both runtime symbols for
  all programs, so the full snapshot-link-inspect-publish chain is
  proven by the green native CLI gate even without a task-bearing
  source.
- Physical spawn/join behavior (clone, trampoline, futex, guard pages,
  failure abort) is independently covered by the six
  `task-runtime-integration` ztests linking the real
  `zom-task-runtime` object directly.

### Decision (adopted at G4-4 closure)

Route 2 is adopted for G4-4 and Route 1 is assigned to the step-6
family. Every layer below the missing Core-branded source fixture is
already proven by project-native tests: translator-level extern
emission and carriers (Route 2 ztests), the link/inspection contract
(native CLI gate with the task object always linked), and physical
runtime semantics (`task-runtime-integration`). Route 1 would introduce
a test-only identity channel in a protected binder/identity area and a
disposable prefix harness solely to bridge a gap that the real
`core/task.zom` closes naturally; its cost is disproportionate and its
output is short-lived. The step-6 milestone adds one ordinary consumer
package to `check-native-run.py` once the real module ships.

## Constraints (carried from D-274/D-344; stop and report on violation)

- Spawn returns the nominal `Task<i64>`, never a bare i64; i64 is only the
  runtime/symbol ABI. Do not export the intrinsics or make them reachable by
  name across packages. Do not degrade the `Task<i64>` declaration type to an
  i64 symbol. The core library stays an ordinary package.
- Role id is the sole lowering selector; no binder/HIR/MIR/LIR selection by
  function name or symbol string. Symbol text appears only as LIR payload.
- If `reject-spawn-consumer` flips green, re-aim it at the next drain layer;
  never delete it.
- Do not add findings to the three pre-existing red CI jobs
  (`check-rfc`, `check-no-internal-versioning`, `check-diff-hygiene`); their
  current failures are confined to RFC 0048/53/54/57/58/59 files.
- If a prerequisite slot is occupied or a change beyond the ACCEPTED RFC 0060
  contract is required, stop with evidence rather than widening scope.

## Gate plan

G4 is a cross-layer codec/identity slice, so it carries the full shared-change
gate once at the boundary: clean sanitizer build, full `ctest --preset
default` (excluding only the cgroup-v2-gated `linux-native-sandbox-integration`
on this host), `bash scripts/run-repo-lint.sh`, and one record plus one
byte-parallel check of both corpus parity channels over 1189 sources with the
coverage JSON backed up first. Iteration between slices uses directed
ztest/lit gates only.

## G4 closure (2026-11-23)

All four G4 slices (G4-1 HIR task nodes, G4-2 MIR TaskSpawn/TaskJoin with
codec, ownership, and mono arms, G4-3 LIR ExternCall, G4-4 LLVM lazy extern,
entry thunk, link registration, and native evidence) are landed and verified at
branch `rfc0060-task-runtime`, commit `c9a2c795`. The per-slice implementation
records above are the change-level evidence; this section records the
capability-to-test mapping and the boundary gate.

Each capability has a project-native passing case in the full suite:

| Capability | Native test |
|---|---|
| HIR task nodes, fact cross-check, stride, capability drains | `hir-module-test` (shards 0-7) |
| MIR TaskSpawn/TaskJoin terminators, codec, ownership walker arms | `built-mir-test` |
| Monomorphization terminator clone (`substituteTerminator`) | `instance-fixpoint-test` (`MonoTaskTerminator.*`) |
| LIR ExternCall, carriers, translation bijection, faults 0x13/0x0a | `lir-translation-validator-test` |
| LLVM lazy extern, thunk address, private linkage | `llvm-translation-test` |
| Checker admission and join-once | `body-generic-nominal-instantiation-test` |
| Physical spawn/join, abort, guard, trap, alignment | `task-runtime-integration` |
| Object emission and native execution | `object-emission-cli`, `native-run-cli` |

Native evidence (real execution, not build-only): `zomc run` of
`tests/integration/core-library/task-spawn-consumer` exits 42, executing a
spawned thread that doubles its argument and a Move-receiver join that returns
the result. This consumer is registered in `native-run-cli` and was the
step-6 work that G4-4 deferred; it now runs in the boundary gate.

Boundary gate at HEAD `c9a2c795`: full `ctest --preset default` 325/325 100%
passed with the ctest process exit code 0 (log
`/tmp/zom-w6/gate-ctest-FINAL3.log`, total 1305s), `run-repo-lint.sh` 42/42,
and a byte-parallel corpus parity check over 1193 sources. Working tree clean.
Local commits only, not pushed.
