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

### G4-4 LLVM lazy extern, entry thunk, link registration, NonScalarCarrier, native

- LLVM: add the lazy extern declaration via `getOrInsertFunction`
  (`llvm-translator.cc` pre-declaration loop at 274-286 is the model), build
  the LLVM FunctionType from the terminator carriers, deduplicate identical
  symbols, and add the ExternCall arm to the terminator switch at `:721` and
  the `isSupportedShape` whitelist at `:175`. `verifyModule` stays mandatory.
- Entry thunk: emit the private-linkage thunk MIR/LIR function (binder-minted
  identity), reusing FunctionAddress for its pointer.
- Link registration: add a `ZOM_RUNTIME_TASK_OBJECT` compile definition and a
  zomc dependency on the `zom-task-runtime` OBJECT target in
  `utils/zomc/CMakeLists.txt`; add the object as a third link input and fill
  the required runtime symbols at `utils/zomc/zomc.cc:2551-2561` in strict
  ascending order (`__zom_task_join` then `__zom_task_spawn`). The
  executable inspector already enforces exact-once definition and rejects
  unresolved `__zom_` references.
- NonScalarCarrier: `validateInstanceBody`'s `BodyPredicateWalker`
  (`mono/instance-fixpoint.cc:258-298`) passes only I32/I64/Bool primitives.
  Demonstrate the scalarized Task<i64> receiver/result as i64 slots passing
  the predicate; changing the predicate is a separately reviewed decision and
  is not the first choice.
- Native evidence and the test-fixture design fork below.

## Native test-fixture design fork (resolve at G4-4, do not block G4-1..G4-3)

The production `zomc` discovers core only at `<exe>/../../share/zom/core`
(`utils/zomc/zomc.cc:859-903`) with no injection flag, and intrinsics are
restricted to the Toolchain/Core component. A user package cannot declare
them, so a CLI `zomc run` end-to-end case needs a core module carrying the
intrinsic declarations. Landing the real `core/src/core/task.zom` is step 6
and out of scope. Options to evaluate with an independent review agent:

1. A CMake test that builds a temporary test prefix with the real core plus a
   test-only task module (fixture under `tests/`, not `core/src/`), copies the
   compiler into that prefix, and drives the CLI via the existing
   `check-native-run.py` / `check-object-emission.py` contract. Keeps the real
   distribution and its digest untouched.
2. In-process LLVM/LIR ztests through the translator (the
   `llvm-translation-test` pattern) proving the extern declaration, symbol
   text, and i64 width in the emitted object, with the CLI `zomc run`
   exit-code case deferred to the step-6 family.

The HIR/MIR/LIR/LLVM node work itself is independent of this choice and
proceeds first.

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
