# RFC 0060 Step 6 Reconciliation: Implemented Nodes vs Contract

Status: active step-6 working record. Date: 2026-11-20. Branch:
`rfc0060-task-runtime`, local commits only.

This document aligns the implemented HIR/MIR/LIR/LLVM/runtime shapes with
the RFC 0060 and RFC 0066 node contracts, records every deviation with a
decision, and defines the remaining step-6 work. It supersedes ad-hoc
notes scattered across the G4 handoff. Every anchor below was verified
against the tree at commit c1eb7a11.

## 1. Method and scope

Read-only contract alignment first, code second. The reconciliation
covers the task spawn/join rail end to end: checker admission, HIR and
MIR records, LIR terminators and verification, LLVM emission, the
freestanding runtime, and the native link path. Distribution, digest,
and the CLI fixture have their own step-6 sections below.

## 2. Contracts verified conforming (no action)

- `kMaxCallArguments = 3` is unchanged in the LIR module.
- `TerminatorKind::ExternCall = 0x0c`, LIR verifier fault
  `ExternSymbolNotInRuntimeDomain = 0x13`, and translation validator
  fault `ExternCallContractMismatch = 0x0a` match the RFC 0060 tag
  plan.
- LLVM lazy extern creation uses `getOrInsertFunction` and deduplicates
  one LLVM function per runtime symbol; the emitted text is
  `declare i64 @__zom_task_join(i64)` and
  `declare i64 @__zom_task_spawn(ptr, i64)`.
- The runtime reference domain is `__zom_`; the executable inspector
  rejects unresolved `__zom_` references and requires each declared
  runtime symbol exactly once.
- The ownership rail has explicit `TaskJoin` handling across its ten
  admission/overlay files; the join-once obligation and the Move
  receiver lifecycle are enforced before HIR publication.
- The freestanding runtime exports `__zom_task_spawn`,
  `__zom_task_join`, and the internal `__zom_task_trampoline`, matching
  runtime/task/task.h and trampoline-x86_64.S.
- Negative marker implementations are a supported language feature with
  positive corpus fixtures
  (`tests/conformance/corpus/09-interfaces/marker_impl_negative_pos_14.zom`)
  and the `MarkerProofEngine` ztest rail, so `impl !Copy for Task<i64>;`
  in core has a language-level precedent even though it is the first
  concrete negative impl inside the core distribution.

## 3. Deviation R1: entry thunk is not emitted with private linkage

### Finding

RFC 0060 requires the spawn entry thunk to be emitted with private
linkage so that thunk symbols never escape the object and two spawn
modules in one program cannot collide at link time. The LIR surface for
this already exists: `lir::Function::linkage()` and
`withLinkage(FunctionLinkage)` with `FunctionLinkage::Internal = 0x02`
(`compiler/lir/lir-module.h:789,811`). However:

- No code outside `compiler/lir/` reads the linkage field.
- `MirToLirLowering::lowerTaskSpawnModule` builds the thunk through the
  general scalar translator and never calls `withLinkage`, so it
  defaults to `FunctionLinkage::External`.
- The LLVM translator hard-codes
  `::llvm::GlobalValue::ExternalLinkage` at the per-LIR-function
  creation site (`compiler/backend/llvm/llvm-translator.cc:286`).
  The second hard-coded site at `:356` creates lazy extern
  declarations of runtime symbols and must stay external: those are
  undefined references resolved by the linked task runtime.

### Consequence

Today every thunk is an exported global. A program containing two
spawn modules would present two same-named extern symbols to the
linker, which is a real duplicate-definition failure, not a cosmetic
modifier gap.

### Decision: implement the field read and internal linkage (no RFC deviation)

1. `lowerTaskSpawnModule` marks the second module function (the thunk)
   with `FunctionLinkage::Internal` through `withLinkage`. The caller
   stays external because it carries the module entry symbol.
2. The LLVM translator maps `FunctionLinkage::Internal` to
   `::llvm::GlobalValue::InternalLinkage` at the per-function creation
   site. Internal (local, named) rather than private (unnamed) keeps the
   symbol visible for verification and debugging while removing it from
   the dynamic/global export set, which is exactly the collision
   boundary RFC 0060 asks for. The lazy extern site is untouched.
3. Red-first ztests: one LIR test asserting the thunk function reports
   `FunctionLinkage::Internal`, one LLVM test asserting the thunk is
   emitted with internal linkage while `__zom_task_spawn` stays an
   external declaration.

## 4. Deviation R2: spawn arguments are restricted to constants

### Finding

The checker role contract is
`task_spawn : (entry: fn(i64) -> i64, argument: i64)`
(`compiler/checker/facts/signature-facts.cc:198`). The whitelist
constrains only the entry (same module, non-capturing, no unsafe
block); it never requires the argument to be a literal. A call
`__zom_task_spawn(f, x)` with `x: i64` a local is therefore admitted by
the checker.

The constancy restriction exists in three lowering layers, not two; the
HIR wall is the largest because the pending shape stores a concrete
literal struct:

- HIR classifier: `hir-builder.cc:1090-1097` looks the argument up in
  `facts.literals()` and calls `rejectTaskCapability()` when it is not
  a literal. The pending shape
  `TaskSpawnInitializerReturn` (`hir-pending.h:1078-1083`) holds a
  concrete `HirScalarLiteralExpression argument`, so admitting a
  reference requires generalizing that field, its classifier, and the
  HIR lowerer that emits the argument node at the fixed seven-node
  stride.
- MIR: `recursive-mir-builder.cc:569` lowers the spawn argument with
  `lowerScalarLiteral`, which only accepts
  `HirScalarLiteralExpression`; a local reference fails the cast and
  MIR construction returns none.
- LIR: `mir-to-lir.cc:8330` gates
  `spawn.argument.kind() == MirOperandKind::Constant`.

The rest of the pipeline already supports a non-constant operand:

- `lirOperandFor` maps any unprojected Copy/Move place to
  `Operand::localUse` (`mir-to-lir.cc:399-400`).
- The MIR builder already has `lowerLocalReference` and
  `lowerParameterReference` producing place-use operands.
- The translation validator's spawn ExternCall contract checks only
  argument zero (the thunk slot), the destination, and the edge; the
  second argument is deliberately unconstrained
  (`translation-validator.cc:1863-1868`), and the SlotSet branch needs
  no extra slot because the argument local already exists in the
  one-to-one MIR-to-LIR map.

### Consequence

A checker-admitted program fails in lowering, which violates the
three-layer rule: bad user source is rejected with a checker source
diagnostic; an internal mismatch is an IrInvariantRejected. A user can
reach this state today through the direct intrinsic call shape, so it
is not a theoretical gap.

### Decision: lower the argument as a normal operand (option A)

Narrowing the checker to reject non-constant arguments would contradict
the accepted RFC 0060 signature, which names `argument: i64` with no
constancy rule, and the runtime ABI takes the value identically whether
it came from a literal or a local. The correct fix is to make lowering
match the contract:

1. HIR: generalize `TaskSpawnInitializerReturn.argument` from a concrete
   `HirScalarLiteralExpression` to a tagged literal/local/parameter
   argument, accept the reference cases in the classifier, and emit the
   matching HIR reference record at the same stride node. The seven-node
   stride is unchanged because the argument is still one node.
2. MIR: in the pending-spawn terminator path, accept a scalar literal
   as today, and additionally accept an unprojected i64 local or
   parameter reference through the existing place-use helpers.
   Projected, aggregate, float, and wrong-width operands keep failing
   closed.
3. LIR: replace the constant-only gate with a gate accepting a constant
   or an unprojected i64 place-use; `lirOperandFor` already covers both.
4. Red-first ztests at the HIR, MIR, and LIR level using a
   local-argument spawn module, plus a fail-closed test that a projected
   or non-i64 operand still returns none.

## 5. Deviation R3: fail-close matrix names the wrong diagnostic code

### Finding

RFC 0060's fail-close matrix (section "Fail-close matrix", row for
`i32/u32/u64/bool/float/... argument or result`) names `ZOM4095` with a
whitelist-condition note. The implementation deliberately routes
width and type conformance through the ordinary argument-type check:
`compiler/checker/body/body-checker.cc:9298-9301` states that the i64
carrier is enforced by the signature role contract plus ordinary
`ZOM4009` argument conformance, so a wrong-width argument never reaches
the whitelist note. `ZOM4095` is `ConcurrencySemanticsUnavailable`;
`ZOM4009` is `TypeCheckerTypeMismatch`.

### Decision: correct the RFC matrix (documentation fix)

The implementation's layering is the better contract: ordinary type
mismatches stay on the generic, well-tested `ZOM4009` rail, and
`ZOM4095` is reserved for the task-specific whitelist structural
conditions (capturing entry, unsafe block, cross-module callee, block
body, modifier forms, un-joined handle, non-local pair shapes). The
RFC 0060 matrix row is split accordingly; no production code changes.

## 6. Syntax surface state and the step-6 fixture decision

### Implemented reality (three-way, not the two-way the RFCs imply)

- The parser accepts the `spawn` keyword and retains a full
  `SpawnExpression` AST node carrying the modifier surface
  (`detached`, `blocking`, `priority(high|low)`) and the wrapped call
  (`compiler/parser/syntax/expression-parser.cc:196-263`).
- The ownership surface admission rejects every `SpawnExpression`
  unconditionally and projects `SurfaceSyntaxKind::Spawn` to
  `ZOM4095 ConcurrencySemanticsUnavailable`
  (`compiler/ownership/admission/surface-admission.cc:1076-1078`,
  projector at `ownership-source-diagnostic-projector.cc:141-143`).
- A direct call naming a function whose callee carries the TaskSpawn
  intrinsic role takes a separate path: the checker registers a Spawn
  requirement only for `CallExpression` nodes
  (`body-checker.cc:10320-10335`) and the G3c whitelist pre-pass
  admits the restricted same-module shape. This path needs no
  `SpawnExpression` and is the one exercised by the G4 ztests.

RFC 0066 section "Guide-Level Explanation" states that the parser
lowers the `spawn` keyword to an ordinary call expression naming the
declared `__zom_task_spawn`, after which no HIR/MIR/LIR layer treats
the keyword specially. That parser desugaring is not implemented, and
the intrinsic declarations are module-private with no export, so a user
package cannot name `__zom_task_spawn` directly either.

### Decision: the step-6 CLI fixture uses the `spawn` keyword via the RFC 0066 desugaring

The direct-call shape remains a core-internal and test-only shape; it
cannot be the user fixture because the intrinsic is private to the
core package by design. The step-6 work therefore implements the RFC
0066-declared desugaring for the zero-modifier form only:

1. The parser rewrites a modifier-free `spawn f(args)` into the call
   expression naming the core `__zom_task_spawn`, preserving source
   spans. Modifier-bearing forms keep their `SpawnExpression` node and
   continue to drain `ZOM4095`; they are explicitly out of step-6
   scope.
2. The desugared call resolves through the ordinary name and identity
   path against the real core module; the surface gate's
   SpawnExpression rejection stays valid because the desugared node is
   a `CallExpression` before the ownership walk runs.
3. The spec chapters and grammar artifacts change in the same commit
   per the five-way spec-alignment rule, including a statement that
   modifier forms are retained but unsupported.
4. The CLI consumer fixture follows the existing
   `tests/integration/core-library/<name>-consumer/` pattern and is
   registered with one `--run-case` entry; it uses
   `let task = spawn compute(21); let answer = task.join();`.

This is the only route consistent with both RFCs without inventing a
new surface: no public wrapper function exists in either RFC, and
exporting the private intrinsic would contradict RFC 0066's explicit
module-privacy statement.

## 7. Production dispatch gap found during this reconciliation

`MirToLirLowering::lowerTaskSpawnModule` has no production caller: the
only reference outside its own declaration is the LIR ztest. The zomc
two-function dispatch chain (`utils/zomc/zomc.cc:1729-1789`) classifies
a two-block caller plus a one-block callee and tries the call-family
lowerers, but no arm recognizes a `TaskSpawn` entry terminator, so the
shape drains even after the checker admits it.

Step 6 adds a spawn arm to that chain: when the selected caller's entry
terminator is `TaskSpawn` and the callee identity matches the thunk,
call `lowerTaskSpawnModule(caller, thunk, types)` before the generic
call arms. The arm is fail-closed: any mismatch leaves `lir` as none
and the existing drain behavior is preserved.

## 8. task.zom landing: blocked by two unimplemented method rails

The intended module content follows RFC 0066 sections 168-203 and R5,
merged: `module task;`, the marker import, `class Task<T>` with the
private i64 handle and the Move-receiver `join` method whose body is
`return __zom_task_join(this.handle);`, the concrete
`impl !Copy for Task<i64>;`, and the two body-less
`#[zom::intrinsic(role = ...)]` declarations. Empirical probing on the
current frontend (2026-11-20, `zomc compile --check` through
run-zomc-package) proves this exact module cannot compile yet.

### Blocker B1: inherent-method `this.field` is not lowered (ZOM4125)

An inherent class method that reads a field drains:

```
class Task<T> { private handle: i64,
  public fn get(this) -> i64 { return this.handle; } }
-> Error [ZOM4125]: method call `get` is not supported yet
```

The `this.<field>` rail that landed in commit 0a7c99bd covers only
trait-impl methods (`impl Get for Pt { fn get(this) ... this.value }`,
verified RC=0 in the same probe session). Inherent class methods take a
different resolver path that still drains. RFC 0066 pins `join` as an
inherent method of `class Task<T>`, so it hits this wall regardless of
receiver kind.

### Blocker B2: a Move-receiver method body is not lowered (ZOM4099)

Even with the field read removed, a Move-receiver body drains:

```
class Task<T> { public fn join(#[zom::param::move] this) -> i64
  { return 0; } }
-> Error [ZOM4099]: this function body uses a construct the compiler
   cannot generate code for yet
```

The corpus itself documents this as a deliberate HIR-level drain
(`move_self_generic_call_hir_drain_neg_69.zom`): the checker admits a
Move-receiver self call on a ground generic nominal and records the
MoveValue adjustment, but the HIR builder lowers only Shared and
Mutable receivers. The body-less declaration form parses and checks,
but provides no implementation, so it cannot be the join that runs.

### Why a workaround does not fit

- The Move receiver is semantically load-bearing: `Task<i64>` is Linear
  (the R5 `impl !Copy`) and `join` must consume the handle exactly once.
  A Shared receiver would break the ownership contract rather than route
  around the gap.
- Moving `join` to a trait impl escapes B1 (trait-impl field reads work)
  but still hits B2 (Move body lowering), so it does not unblock the
  end-to-end path.
- A body-less declaration compiles but leaves `task.join()` with no
  lowered body, so no CLI run case is possible.

### Options

1. Implement the two rails as a prerequisite milestone, each red-first:
   inherent-method `this.field` resolution (checker resolver plus HIR
   verifier lookup, mirroring the 0a7c99bd trait-impl change) and
   Move-receiver HIR/MIR lowering (extend the receiver builder beyond
   Shared/Mutable). This is the correct keystone; the entire
   intrinsic/LIR/LLVM/runtime/link substrate already landed waiting
   for an entry body.
2. Redesign the core surface around a trait-impl join with a Shared or
   Mutable receiver. Rejected: it cannot express the required one-shot
   Linear consumption and would contradict the RFC 0066 ownership model.
3. Defer task.zom and the CLI fixture until option 1 lands, keeping the
   landed substrate (R1 linkage, R2 LIR place operands, lazy extern,
   link registration). The test-fixture fork's Route 2 already covers
   every layer except this entry body.

Recommendation: option 1 as a dedicated prerequisite slice, then
task.zom. Do not add a non-compiling task.zom to the distribution: the
`core-library-install-consumer` ctest compiles the installed core and
would fail, taking down every native run.

### Keystone execution map for resolving B1 and B2

Both rails are prerequisite compiler work; the G2 checker already
admits the shapes and records the facts, so this is lowering work, not
new admission. Each rail lands red-first.

#### Test seam (built before the four layers)

No test synthesizes a HIR module directly, and forging one would bypass
the real checker/HIR/MIR contracts. Rather than add a synthetic-builder
fixture, the seam reuses the production pipeline: a non-aborting
`MirPipelineProbe` in
`tests/unittests/compiler/mir/mir-pipeline-fixture.h` runs parse -> bind
-> check (which contains HIR build/verify, MIR build, and the ownership
overlay) on one minimal source and records the stage results instead of
asserting success. It exposes `checked()`, the published HIR/MIR module
counts, and per-`DiagID` diagnostic counts, so a layer transition is
observable: pre-fix the Move source fails with one ZOM4099 and publishes
zero modules; post-fix it compiles and publishes both. This is the
single-module option (b), deliberately independent of parser desugaring,
core task.zom, and the package consumer. The seam's first two tests are
the B2 red baseline and the join-once negative guard
(`built-mir-test.cc`), so the four-layer work has a committable
red/green target at every step.

A source subtlety the seam exposed: an *inherent Move method that has a
body* (or reads `this.field`) is rejected earlier at the checker with
ZOM4125 (the B1 rail). The pure B2 drain (ZOM4099 at HIR) is reached
only with the body-less Move-method declaration the drain corpus uses,
so the B2 red source keeps the declaration form and isolates call
lowering from method-body lowering.

B2 (Move-receiver body) anchors and the no-isolated-seam constraint:

- There is no test that synthesizes a HIR module, so B2 cannot be
  red-first at a single layer; the only honest driver is an end-to-end
  corpus compile. The red fixture is
  `tests/conformance/corpus/04-expressions/move_self_generic_call_hir_drain_neg_69.zom`,
  whose lit `.check` currently asserts a failing `zomc compile --check`
  with `ZOM4099` at the `return task.join();` line. Flip it to an
  accepted compile (drop the leading `!` and the diagnostic block) once
  the chain lands; keep a separate drain fixture for any still-unsupported
  Move form rather than weakening this one.
- Shape detection: `compiler/hir/hir-shape.cc` sets
  `returnsReceiverCall` (~4227, 4850) and the related receiver booleans
  (~2704, 4544) for Shared/Mutable shapes. A Move call matches none of
  them today, so a Move receiver-call shape must be recognized here
  before the builder can classify it.
- Explicit HIR drain: `compiler/hir/build/hir-builder.cc:10254-10263`
  intercepts `ReceiverMode::Move` and returns
  `UnsupportedSourceConstruct`. Removing it requires a real Move
  receiver-call shape, not just dropping the guard. The
  `HirReceiverCallExpression` record already carries `receiverMode` and
  `receiverAdjustments` (`hir-module.h:399-415`), so no record change is
  needed; the work is classification and materialization.
- The borrowed-call return shapes immediately below (~10264,
  `returnsReceiverCall` / `returnsParameterReceiverCall`) handle Shared
  and Mutable receivers; add a Move counterpart. A Move call carries the
  checker-produced MoveValue adjustment rather than the
  ReborrowShared step the Shared path expects.
- MIR: `compiler/mir/build/mir-builder.cc` `buildReceiverCallReturn`
  (~4639) hard-requires `receiverMode == Shared`, exactly one
  `ReborrowShared` adjustment, and lowers the receiver through
  `placeUse` (a copy). A Move strategy must instead consume the receiver
  with `MirOperand::move`, expect the Move adjustment / zero reborrow,
  and preserve the one-shot Linear consumption. The strategy is
  registered in the dispatch table near `mir-builder.cc:8422`.
- The exact Move contract is already pinned by the checker at
  `compiler/checker/inference/checked-facts.cc:2706-2716`: the source is
  the owner local's nominal type, the destination is the ground nominal
  parameter type, and `adjustment.steps` has exactly one element equal to
  `ReceiverAdjustmentStep::MoveValue` (0x07). The MIR Move strategy
  should require `receiverMode == Move`, `adjustments.size() == 1`,
  `adjustments[0] == MoveValue`, then `MirOperand::move` the owner local;
  any other shape stays fail-closed. That comment names HIR as the
  intended drain site until this keystone lands.
- The node resolver already maps receiver calls
  (`hir-node-resolver.cc:48`), and the ownership overlay consumes the
  resulting Move event; verify the overlay treats the moved receiver as
  consumed exactly once and rejects a second use.
- Do not widen any one of these gates without the whole chain producing
  and accepting the shape, or the builder emits what a downstream
  verifier rejects and the failure becomes an internal incident instead
  of a source diagnostic.

B1 (inherent-method this.field) anchors:

- The trait-impl rail works since commit 0a7c99bd via
  `enclosingImplementation` and `enclosingMethodReceiver`
  (`compiler/checker/body/body-checker.cc:2404,2425`); inherent methods
  resolve through `MemberSignatureScope` (e.g. body-checker.cc:1868,
  2502, 4337) and do not get the same field-read resolution.
- Mirror the 0a7c99bd change on the inherent path: extend the enclosing
  receiver resolver so an inherent class method learns its owner nominal,
  and move the HIR verifier signature lookup in lockstep (the two gates
  must change together or the builder emits a shape the verifier
  rejects). Red-first fixture: an inherent class method returning
  `this.field`, modeled on the trait-impl `impl Get for Pt` case that
  already passes.

Ordering: B2 is the harder and semantically load-bearing rail; land it
first with its own ztests, then B1, then task.zom validates both at
once. Do not widen either gate without its paired producer and
verifier.

### Blocker B2 resolution (landed 2026-11-21)

The Move-receiver return-position carrier now compiles end to end on an
aggregate-initialized owner local. The slice is red-first against the
`MirPipelineProbe` keystone case and lands as one atomic change across
the HIR builder, the HIR verifier, and the MIR sequential rail. The
ownership overlay required no change.

Two anchors in the map above were corrected by what the code actually
does:

1. `hir-shape.cc` needed no change. `returnsReceiverCall` already fires
   for every dot-member call, including a Move receiver
   (`hir-shape.cc:4844-4850`), and `HirReceiverCallExpression` already
   carries `receiverMode` and `receiverAdjustments`. The work was
   classification inside the builder, not new shape recognition.
2. The MIR carrier is the general sequential construction rail in
   `compiler/mir/built-mir.cc` (the two-statement
   aggregate-local-plus-receiver-call block), not a new entry in
   `mir-builder.cc`'s `kStrategyTable`. The map's
   `buildReceiverSelfCallReturn` (~4639) is a different shape: it
   forwards the implicit `this` parameter inside a method body
   (`return this.n()`), whereas the keystone consumes an owner local in
   a free function. The Move branch is a pure insertion beside the
   Shared/Mutable block with zero changes to existing rows; it omits the
   borrow temporary and `BorrowCreation`, moving the user local directly
   as the call's sole operand.

A third, previously unmapped wall determined the green carrier's shape.
The drain corpus form (`let task: Task<i64>; return task.join();`) uses
an *uninitialized* owner local, and no receiver-call pending shape
matches it: the uninitialized-local return arms require the receiver
call to be absent, so it falls through to the generic materializer. The
green keystone therefore uses an aggregate-initialized local
(`let task = Task<i64> { handle: 0 }; return task.join();`), structurally
identical to the passing Shared `Cell { ... }; cell.get()` family,
differing only in receiver mode, the single `MoveValue` step, and the
by-value nominal parameter. The uninitialized form stays a clean
`ZOM4099` capability drain until R2's spawn initializer becomes its
first real producer; a dedicated probe pins that drain and asserts zero
incidents. Because the lit corpus fixtures (`neg_69`, `neg_70`,
`dyn_move_self_neg_01`) all use uninitialized or `dyn` receivers, none of
them flips and their `.check` files are unchanged.

The HIR verifier's aggregate-local receiver arm
(`compiler/hir/hir-module.cc`) generalizes the expected mode, adjustment
step, and receiver-parameter check from the call's mode: a Move receiver
validates a nominal by-value parameter identical to the receiver source
type, while the Shared/Mutable path keeps the `ReferenceTypeData`
mutability-and-referent contract verbatim behind an `else`. The
ownership overlay already models an `OperandMove` on the ordinal-0
receiver under `MirCallEffect::NoActivation`
(`ownership-event-overlay.cc:2235`), so the single Linear consumption is
accepted and a reuse is still rejected upstream by the join-once
obligation (the `neg_70` ZOM4095 guard stays green).

Evidence: the keystone probe reports `checked()`, one HIR and one MIR
module, zero diagnostics, and zero incidents; the uninitialized-local
probe and the join-once negative guard stay on their fail-closed
diagnostics; `built-mir-test` and `hir-module-test` pass in full; the
change is byte-confined to the Move path with no Shared/Mutable row
modified (`git diff -w` shows the HIR builder's Shared block as
whitespace-only and the MIR file as pure insertion).

### Distribution wiring inventory (apply once B1/B2 are resolved)

Ten edit points across three files, not the six originally estimated:

- `cmake/utils/core-library.cmake` (6): `ZOMCORE_BUILD_TASK` variable;
  add_custom_command OUTPUT; copy_if_different COMMAND; its DEPENDS
  entry; the `zomcore-distribution ALL` target DEPENDS; the
  `install(FILES ...)` core group.
- `tests/cmake/verify-core-source-install.cmake` (3):
  `ZOM_INSTALLED_TASK` variable; the `ZOM_REQUIRED_FILE` list; the exact
  `ZOM_EXPECTED_FILES` set.
- `tests/cmake/verify-core-library-install-consumer.cmake` (1, missed in
  the original plan): the exact `ZOM_EXPECTED_CORE_FILES` set at lines
  33-39. This test also performs the real core compile, so it is the
  end-to-end validation that task.zom is well-formed.

## 9. Step-6 sequencing and acceptance mapping

Landed:

1. R1 thunk internal linkage (commit 117f9c75) and the LIR half of R2
   non-constant operand acceptance (commit 4f20100c), both red-first.
2. R3 RFC 0060 matrix correction (commit d0ddd863) and this
   reconciliation doc.
3. Prerequisite keystone (section 8 blockers B1+B2) plus the C1+C2
   receiver-field direct-call keystone. B1/B2 and the generic Move
   `this.field` self type landed across de96dd93, 79c5e3f0, e60898af,
   7b8e0e7f, and b5ca4609; see section 10.
5. `core/src/core/task.zom` and the ten distribution edit points
   (commit 172c60e3), validated by both core install ctests.
6. Distribution digest: the sibling `SHA256SUMS` carrier was chosen
   (see `0060-distribution-digest-decision.md`) and implemented with
   runtime verification (commit f35d7bed).

Remaining, in dependency order:

4. HIR pending-shape generalization plus the MIR spawn-argument widening
   as one testable slice (the LIR half is already done; HIR+MIR have no
   isolated test driver and are only reachable through the full
   pipeline once task.zom and the parser desugaring exist).
7. Parser desugaring and surface adjustment per section 6, then the
   consumer fixture and its `--run-case` entry.
8. zomc spawn dispatch arm per section 7.
9. Closure gate: full `ctest` excluding the cgroup-gated sandbox
   integration, `run-repo-lint.sh`, and dual-channel corpus parity.

### Recorded deviation: task `join` result type

RFC 0066 spells `join(#[zom::param::move] this) -> T`, but the
implementation spells it `-> i64` (commit 172c60e3). The body checker
validates generic method bodies once against the open parametric self,
so an `i64` intrinsic return cannot unify with an open `T` (ZOM4009).
At the only admitted `Task<i64>` instantiation the observed type is
identical and the runtime ABI is i64-only. The full rationale, the
alternative (per-instantiation body checking), and its cost are in
`0066-task-join-return-type-decision.md`. No other RFC 0066 declaration
changed: the `class Task<T>` shape, the Move receiver, the
`impl !Copy for Task<i64>;` negative impl, and both body-less
intrinsics match the RFC.

Acceptance from the milestone authorization maps directly: real
`zomc run` task case with JUnit evidence (items 7-9), reproducible
digest verification (item 6), this reconciliation table (this
document), and the full gate (item 7).

## 10. R2 join-body reconnaissance after B1 (2026-11-21)

B1 (inherent `this.field`) and B2 (Move-receiver call) are both landed.
The real `task.zom` join body is not `return this.field` but
`return __zom_task_join(this.handle);`: the receiver field is the
ARGUMENT of a direct call, a shape neither keystone covered. Three
throwaway `MirPipelineProbe` controls mapped the next walls; each drains
with a clean source diagnostic and zero internal incidents, so
fail-closed is intact.

| Probe | Body shape | Result | Wall |
|---|---|---|---|
| A | non-generic Move, `return helper(this.value)` | ZOM4125 | C1 |
| B | generic Move, `return helper(0)` (literal arg) | ZOM4099 | C2 |
| C | non-generic Shared, `return helper(this.value)` | ZOM4125 | C1 |

### C1 (checker, ZOM4125): receiver field is not admitted as a call argument

Probes A and C both reject at the body checker regardless of receiver
mode (Move or Shared) and regardless of generics. The existing
`thisReceiverFieldShape` resolves a field read only in the positions the
admitted return shapes consume; a call expression whose operand is a
receiver-field place has no resolution rail, so the call site drains as
`MethodCallSemanticsUnavailable`. Because the Shared control hits the same
wall, this is a missing operand rail, not a Move-only extension. Opening
it means admitting a receiver-field place (the by-value nominal for Move,
the dereferenced referent for Shared/Mutable) as a direct-call argument in
the checker call shape, with the place/member facts the HIR and MIR
argument lowering already consume for ordinary parameter places.

### C2 (HIR, ZOM4099): method bodies admit no call-return shape

Probe B passes the checker with a literal argument, so the call itself is
accepted once its operand is simple, but the HIR method-body admission
(`functionReturnShape` plus the `methodReceiverIsBorrowed`/
`methodReceiverIsMove` gates) recognizes only literal, identifier,
unary/binary, aggregate, and receiver-field returns; a
`return callee(...)` shape in a method body has no pending shape and
drains as `FunctionBodySemanticsUnavailable`. This is the HIR mirror of
the free-function direct-call rail, scoped to a method receiver.

### Sequencing implication

The `task.zom` join needs C1 and C2 opened together with the matching MIR
lowering before the module can compile; neither is reachable through the
distribution wiring alone. This is a distinct red-first keystone (a
receiver-field-as-call-argument rail across checker, HIR, and MIR),
comparable in scope to B2, and is the new first implementation item of
section 9 step 4. The free-function direct-call carrier and the ordinary
by-value parameter field-return projection already exist as the patterns
to compose; no new type machinery is expected because B1 established the
parametric self type end to end. The reconnaissance probes were
throwaway and reverted, so the tree stays green; proper red-first probes
are created inside the implementing slice.

### C1+C2 landed (2026-11-21)

The receiver-field-as-call-argument rail now compiles end to end. Two
directed probes in `built-mir-test.cc` (a Move-receiver method and a
Shared-receiver method, each `return helper(this.<field>);`) are green
with zero diagnostics and zero incidents, one HIR and one MIR module.

C1 (checker): the direct-call argument admission in
`BodyChecker::check` gains a receiver-field carrier. Because the
receiver-field node-type fact is produced by the
`OwnerLocalFieldReference` rail in a later stage, the argument type is
resolved directly from `thisReceiverFieldShape` when the node-type entry
is still absent, mirroring the deferred owner-local carrier. An exact
type match is required; a disagreement is an ordinary `ZOM4009`
mismatch. The fail-closed drain for every other unadmitted operand is
unchanged.

C2 (HIR) and MIR:

- `FunctionReturnShape` gains `returnsReceiverFieldCall`, recognized in
  the method classifier for a sole `return <free-fn>(this.<field>);`
  (an IdentExpr callee, no type arguments, one dot-projection argument).
- The HIR builder materializes that argument as a
  `HirDirectCallArgument` pairing the receiver parameter key with one
  field, cross-checked against the checker member and place facts. A new
  self-contained verifier arm validates the source shape, the
  receiver-keyed place, and the receiver-less direct call fact over a
  fixed four-node stride.
- `lowerDirectCallReturnFunction` now propagates the method receiver
  instead of dropping it; free-function shapes still carry a none
  receiver, so they are byte-identical.
- The MIR `strategyDirectCall` gate admits a receiver-bearing method
  only when every argument is a receiver-field projection, and
  `buildDirectCallReturn` declares the receiver as the leading
  parameter local. A by-value Move receiver needs one field step; a
  borrowed Shared/Mutable receiver dereferences to the owner nominal
  first and then steps the field, matching the B1 receiver-field
  projection.

The new `HirDirectCallArgument` carrier (parameter plus field) is
narrow: the strategy and verifier reject any other receiver-bearing
argument shape, so unrelated method calls keep their capability drains.
Shared/Mutable behavior is extended, not re-routed; the B1
`return this.field` path and the free-function direct-call path are
untouched.

Verification: `built-mir-test` 94/94, `hir-module-test` 157/157,
body-checker 24/24, generic-nominal-instantiation 27/27, marker-proof
15/15, and the `neg_69` (still ZOM4099) / `neg_70` (still ZOM4095) plus
closed receiver-field lit cases green.

## 11. Recorded deviation: implemented lowering subset of the task forms

The RFC's guide-level examples show a three-statement caller with a literal
spawn argument (`let task = spawn compute(21); let answer = task.join(); return
answer;`). The current production lowering admits a narrower shape, and the
specification (`docs/spec/chapters/15-concurrency.md` section 15.3) describes
exactly that narrower shape rather than the RFC guide sketch.

The only caller shape lowered to executable code is the four-statement
combined form with an owner-local seed argument:

```zom
fn entry() -> i64 {
    let seed: i64 = 21;
    let task = spawn compute(seed);
    let answer = task.join();
    return answer;
}
```

Admitted by the checker but not yet lowered (fail-closed `ZOM4099`): a literal
spawn argument, a parameter spawn argument, more than one spawn/join pair in a
function, and a spawn/join pair inside a method body. Zero-argument spawn is not
admitted at the language surface; only the exactly-one-argument call form is,
so the RFC's "zero- and one-argument" admission and acceptance wording describes
design intent, not the current slice. The runtime's zero-argument two-word ABI
path is exercised directly by the runtime integration test, not through the
language surface.

`Task<i64>` as a callable parameter is rejected with `ZOM4095`; as a function
return type or aggregate field it is not currently nameable and is rejected by
ordinary type-name resolution (`ZOM4120`) or a later capability drain. These
signature positions are not part of the admitted let/join local pair.

These gaps are the remaining work for full RFC 0060 conformance; they are
capability limits of the current lowering, not language-level guarantees.
