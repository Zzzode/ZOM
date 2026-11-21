# RFC 0060/0066 step-6 decision: how the `spawn` keyword reaches the private task intrinsic across packages

Status: decided 2026-11-21. Branch `rfc0060-task-runtime`, local commits only.
This records a design fork discovered while opening the end-to-end
`spawn f(arg)` consumer slice (R2 step (4)). No production source is changed by
this record; the tree stays at the clean `ce5ed8cc` boundary with the red
`task-spawn-consumer` fixture.

## Context

The freestanding task intrinsics in `core/src/core/task.zom` are private to the
core package by construction:

```zom
#[zom::intrinsic(role = task_spawn)]
fn __zom_task_spawn(entry: fn(i64) -> i64, argument: i64) -> Task<i64>;
```

There is no `export`, so ordinary lexical/module name resolution from a user
package cannot name `__zom_task_spawn`; the documented intent (task.zom lines
10-12) is that user code reaches it only through the `spawn` keyword surface.

The entire RFC 0066 G4 downstream is keyed on a **two-argument
`CallExpression` whose callee resolves to the `TaskSpawn`-role definition**:
the G3c whitelist (`rejectTaskIntrinsicWhitelistViolations`), the node-keyed
`CheckedFactGroup::Spawn` requirement (body-checker.cc:10404-10415),
`HirTaskSpawnExpression{callee, entryCallee, argument}`,
`MirTaskSpawnTerminator{entry, argument, ...}`, and the LIR
`lowerTaskSpawnModule` all read that shape. The parser today already represents
zero-modifier `spawn compute(seed)` as
`SpawnExpression{0, 0, ExprStmt(CallExpr(compute, [seed]))}`, which the checker
drains to `ZOM4095` because it is not an intrinsic call.

Two structural facts bound the design:

1. The parser has no `CompilerSession`, module graph, or binding store. It can
   synthesize syntax but cannot resolve a name to a `DefId`; binding is the
   binder's job and runs per module against the verified graph. So "parser
   desugar to a name" can only emit an identifier; the cross-package
   resolution must happen in the binder.
2. The intrinsic role is already visible across packages. The canonical
   overload header carries `Maybe<CoreIntrinsicRole> intrinsicRole`
   (`identity/canonical/overload-header-data.h:58`), and the session-scoped
   `checker::signature::IntrinsicRoleRegistry` already maps role to owner
   `DefId` (currently write-only). No new cross-module data channel is needed.

The LIR side is ready for a non-literal argument: `lowerTaskSpawnModule`
(mir-to-lir.cc:8311) already admits a constant **or** an unprojected
Copy/Move place as the spawn argument (lines 8332-8335), synthesizes the thunk
address slot, and emits the `__zom_task_spawn` ExternCall. The literal-only
restriction lives upstream: the HIR `TaskSpawnInitializerReturn` shape and the
recursive MIR builder's `lowerScalarLiteral` call
(recursive-mir-builder.cc:567-573). `lowerTaskSpawnModule` has zero callers;
the zomc dispatch ladder (utils/zomc/zomc.cc:1676-1789) never selects it.

## Options

### Option A (chosen): parser desugar to the two-arg intrinsic call, binder role-resolves the reserved `__zom_` callee

1. Parser: the admitted zero-modifier call form `spawn f(a)` desugars to a
   two-arg `CallExpression` whose callee is a synthesized identifier in the
   reserved `__zom_` domain and whose arguments are `[f, a]`. Block-form
   `spawn detached { ... }` stays on `SpawnExpression`.
2. Lexer/parser: reserve the `__zom_` identifier prefix for compiler synthesis
   and reject user-written identifiers with that prefix with a clean
   diagnostic. The prefix is then the unambiguous synthesis marker, so no AST
   schema field or node-flag change is required.
3. Binder: one narrow role-resolution hook. When a call callee carries the
   reserved synthesized name, match it to the core intrinsic `DefId` through
   the canonical header's `intrinsicRole` (or a reader added to
   `IntrinsicRoleRegistry`) and emit the ordinary `nodeBindings`
   `DefinitionBindingTarget`. The intrinsic stays non-exported; the keyword
   remains the only user surface.
4. Checker/HIR/MIR/LIR then consume exactly the shape G4 already produces and
   tests, with the non-literal argument widening confined to a new HIR
   initializer shape and a Copy/Move operand in the recursive builder.

- Cost: a small, explicit hook in the protected binder plus a lexical
  reservation and spec update; maximal reuse of the tested G4 call path, so the
  delicate checker fact/whitelist and HIR/MIR code need no structural
  adaptation.
- Benefit: the synthesized node is indistinguishable downstream from the
  same-module intrinsic calls already covered by the G4 ztests, and the
  keyword-only invariant is enforced by the reserved prefix rather than by
  convention.

### Option B: keep `SpawnExpression`, virtualize the intrinsic call in the checker

Do not synthesize a name. The binder leaves `SpawnExpression` alone; the
checker finds the `TaskSpawn` `DefId` by scanning its own cross-module
`signatureFacts` for the role and presents the spawn to the fact pipeline
itself, using the inner one-arg `f(a)` call as entry and argument.

- Cost: no binder or lexer change, but the whitelist, Spawn-requirement
  creation, and HIR builder are all hardwired to a two-arg `CallExpression`
  (fixed `arguments.size() == 2`, `entryArg = arguments[0]`). Each must grow a
  parallel `SpawnExpression` reading path over a structurally different node,
  duplicating the call rail inside the checker and HIR.
- Benefit: keeps the binder untouched and uses the node kind itself as the
  marker.

## Decision

Adopt Option A. It concentrates the new work in one well-contained binder hook
and one lexical reservation, while reusing the two-arg intrinsic call shape that
every downstream stage and the existing G4 ztests already validate. Option B
avoids the protected binder but forks the checker/HIR spawn handling into two
node paths, which is a larger and more error-prone surface for no gain in
observable behavior. The `__zom_` reservation preserves the documented
keyword-only invariant: a user cannot name the intrinsic directly, and the
compiler-synthesized reference is the only one that can bind.

### Industry practice note (auditable justification)

Placing the keyword-to-intrinsic resolution in the name-binding layer rather
than the syntax layer follows the standard front-end separation used by Rust,
Swift, and C++: the parser produces a context-free syntax tree and performs no
symbol resolution, while name binding maps syntax to canonical definitions using
the full module/visibility graph. Rust desugars `?`, `async`, and format macros
to ordinary calls to library/core macros and lang items whose resolution is
carried by the resolver and `#[lang = "..."]` items, not by parser-side symbol
tables; Swift resolves compiler-known declarations through the lookup layer; C++
binds compiler builtins and operator functions in semantic analysis. The common
invariant is that the parser never needs a session or a cross-module graph, so
parsing stays pure, replayable, and independent of import order. Reserving a
synthesis marker (`__zom_`) and resolving it in the binder keeps ZOM aligned
with that boundary: the parser only emits syntax, and the single place that
understands cross-package visibility and intrinsic roles decides the canonical
target.

## Follow-on scope confirmed during the investigation

- HIR: add a non-literal spawn initializer shape whose argument is a local
  reference rather than a `HirScalarLiteralExpression`.
- Recursive MIR builder: resolve that argument to an unprojected Copy/Move
  operand (the LIR lowerer already accepts it); keep projected places
  fail-closed.
- zomc: add a `TaskSpawn` arm to the two-function ladder that selects
  `lowerTaskSpawnModule` when the caller entry terminator is `TaskSpawn`.
- Fixture shape (W6): the currently admitted LIR caller is two blocks,
  `TaskSpawn` then a constant return; it does not yet include a `TaskJoin`
  continuation. Either the first end-to-end fixture is spawn-then-return, or
  `lowerTaskSpawnModule` is extended to the spawn -> join -> return three-block
  caller. The `!Copy`/Move consumption of an unjoined `Task<i64>` handle must be
  checked before choosing the spawn-only form; this is the first verification
  step of the implementation, not assumed here.
