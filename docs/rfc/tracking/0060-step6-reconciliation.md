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

## 8. task.zom landing notes

The module content follows RFC 0066 sections 168-203 and R5, merged:
`module task;`, the marker import, `class Task<T>` with the private
i64 handle and the Move-receiver `join` method, the concrete
`impl !Copy for Task<i64>;`, and the two body-less
`#[zom::intrinsic(role = ...)]` declarations. The R5 negative-impl
requirement is mandatory even though the guide skeleton omits it.
Distribution wiring changes six CMake sites (three in
`cmake/utils/core-library.cmake`, three in
`tests/cmake/verify-core-source-install.cmake`); missing any one fails
the installed-file-set assertion.

## 9. Step-6 sequencing and acceptance mapping

1. R1 thunk internal linkage and R2 operand lowering (code, red-first
   ztests, directed gate).
2. R3 RFC 0060 matrix correction (docs only) and this reconciliation
   doc landing.
3. `core/src/core/task.zom` plus the six CMake distribution sites.
4. Distribution digest carrier: one-page decision record choosing
   between a `Zom.toml [distribution]` section and a sibling checksum
   manifest, then implementation with reproducible verification. No
   digest mechanism exists in the tree today.
5. Parser desugaring and surface adjustment per section 6, then the
   consumer fixture and its `--run-case` entry.
6. zomc spawn dispatch arm per section 7.
7. Closure gate: full `ctest` excluding the cgroup-gated sandbox
   integration, `run-repo-lint.sh`, and dual-channel corpus parity.

Acceptance from the milestone authorization maps directly: real
`zomc run` task case with JUnit evidence (items 5-7), reproducible
digest verification (item 4), this reconciliation table (this
document), and the full gate (item 7).
