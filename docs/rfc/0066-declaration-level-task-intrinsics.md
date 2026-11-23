---
rfc: 66
title: Declaration-Level Task Intrinsics And Generic Handle Methods
type: language
status: ACCEPTED
author: ZOM Compiler Team
review-manager: rfc
required-owners: [lexer-parser, binder-checker, ir-backend, runtime-memory, spec-audit, verification]
approvers: [lexer-parser, binder-checker, ir-backend, runtime-memory, spec-audit, verification]
created: 2026-11-16
updated: 2026-11-23
area: language
requires: [25, 56, 60]
supersedes: []
superseded-by: []
discussion: docs/rfc/tracking/0066-declaration-level-task-intrinsics-review.md#discussion-record
decision: docs/rfc/tracking/0066-declaration-level-task-intrinsics-review.md#decision-record
implementation: docs/rfc/tracking/0066-declaration-level-task-intrinsics-review.md#implementation-tracker
tracking-issue: docs/rfc/tracking/0066-declaration-level-task-intrinsics-review.md#review-tracker
---

# RFC 0066: Declaration-Level Task Intrinsics And Generic Handle Methods

## Summary

RFC 0060 needs a user-facing `Task<i64>` handle with `spawn` and a consuming
`join`. An earlier direction put the type and its operations entirely in the
compiler with no corelib declaration (RFC 0060 tracker decision D273). D274
withdrew that direction because two hard constraints make it unimplementable:
the body checker holds a const identity authority and cannot mint DefIds, and
the marker authority cannot attach a negative-Copy proof to a nominal with no
parsed impl declaration. Holding a core-library type's identity inside the
compiler while the core package cannot name it is also an architecture
inversion.

This RFC defines the missing language capability properly. The core library
declares `Task<T>` and its operations in ordinary `.zom` source as the single
source of truth, and the compiler supplies only the operation bodies through a
general, declaration-level intrinsic channel built on verified identity rather
than name recognition. It also opens the narrow generic handle-method surface
those declarations require. The intrinsic declaration channel is the reusable
mechanism RFC 0063 later uses for `Sender<T>`, `Receiver<T>`, `Mutex<T>`,
atomics, and futex waits; the Move-self method opening in this RFC is
deliberately narrower and does not by itself express RFC 0063's
borrowed-receiver APIs (see R9).

## Motivation

The task runtime work is blocked on two language gaps that a compiler-owned
synthetic type cannot paper over.

1. Core has no way to declare a compiler-provided operation. `core/` is a
   regular package (`core/Zom.toml` carries name, version, and edition;
   `core/README.md` describes it as the reference ordinary project). There is
   no intrinsic declaration syntax: `intrinsic` is an ordinary identifier, and
   RFC 0025 deliberately removed the token. A module-level body-less
   `fn name(...);` parses and binds a header today, but it is collapsed into an
   ordinary `FunctionDecl` with an empty block and has no body-provision
   channel, so it drains before lowering. Only `extern "C"` has a distinct
   body-less AST node and an implemented meaning (foreign symbol import); it
   rejects generics and receivers and has no intrinsic-id carrier.
2. A generic nominal cannot expose a method whose type mentions the owner's
   type parameter. Generic nominal instantiation already lowers end to end
   (commit a8bb0832): `Task<i64> { handle: 7 }` flows checker, HIR, MIR, LIR,
   and native execution, and two-parameter shapes such as `Pair<i64, i32>`
   are covered at checker-fact level. But method `CallableSignature`s resolve
   type names only against method-level generic parameters, so
   `fn join(#[zom::param::move] this) -> T` on `class Task<T>` has no
   published signature, and
   generic receiver calls drain ZOM4125.

A compiler-owned synthetic `Task` was prototyped as a shortcut and rejected on
two hard constraints discovered during review and re-verified in source: the
body checker's const `CheckerIdentityAuthority` cannot mint DefIds (only
binder materialization and the driver can; the semantic type store rejects
unknown DefIds), and no marker-authority API can assign a non-Copy or Linear
proof to a synthetic nominal because negative marker proofs arise only from
parsed impl declarations. The correct fix is therefore to make core able to
declare the type and the operations itself.

The problem must be solved now because RFC 0060's spawn and join user surface
cannot land without it, and RFCs 0062 and 0063 depend on the same declaration
mechanism. Solving it once as a general channel avoids per-type compiler
special cases.

## Goals

- Let the core library declare `Task<T>`, its consuming `join` method, and the
  private spawn/join operations in `core/src/core/task.zom` as the single
  source of truth for names and signatures.
- Provide a declaration-level intrinsic channel that binds a compiler-provided
  body to a source declaration through verified identity: a closed role enum
  attached to a DefId inside the trusted core crate identity, never through
  name or path text in any phase after parsing.
- Verify structurally that every intrinsic declaration matches the role's
  required signature, and reject any intrinsic declaration outside the core
  toolchain component.
- Open the narrow generic-method surface the handle requires: an owner-generic,
  Move-receiver, zero-method-generic method on a nominal with ground type
  arguments.
- Fix the complete receiver-mode vocabulary (Move, Shared, Mutable) and its
  additive extension guarantee in G0, so the RFC 0063 borrowed-receiver
  methods are pure normalization additions over existing canonical tags with
  no AST or codec migration.
- Keep every other generic-method and intrinsic shape fail-closed with its
  current diagnostic, and deliver the work in independently verifiable slices
  with no mega-gate and no slice resting on the main branch while an
  enumerator lacks a producer.

## Non-Goals

- General generic methods: borrowed generic receivers, method-level type
  parameters, and generic impl-head dispatch keep draining ZOM4125. The
  vocabulary that names Shared and Mutable receivers is defined in R10, but
  their generic-method normalization and call arms are not implemented here.
- Generic or conditional marker grammar. The concrete `impl !Copy for
  Task<i64>;` form is used until RFC 0062 provides the generic form.
- The RFC 0063 types and roles themselves (`Sender<T>`, `Receiver<T>`,
  `Mutex<T>`, atomics, futex). This RFC only designs the channel they will use.
- New task runtime mechanics. The clone, `CLONE_CHILD_CLEARTID`, futex,
  trampoline, and symbol contracts remain exactly as accepted in RFC 0060.
- Monomorphization beyond the ground instantiations RFC 0056 already admits.
- User-declared intrinsics. Only the toolchain core component may carry the
  intrinsic attribute.
- Any wire-version byte, codec epoch, or revision suffix on internal
  contracts.

## Prior Art

Mature compilers uniformly put primitive declarations in the standard library
and give the compiler a private body mechanism; the variation is how identity
is established.

- Rust: libcore declares intrinsics in `extern "rust-intrinsic"` blocks and
  binds compiler behavior to lang items. ZOM copies the split between a
  public ZOM wrapper and a private compiler-backed declaration, which is also
  exactly the shape RFC 0025's Runtime ABI Boundary prescribes. ZOM avoids
  Rust's historical weaknesses, path- and name-string lang matching and a
  large sprawl of per-type lang items, by binding a closed role enum to the
  declaration's DefId inside core's crate identity and requiring a separate
  accepted RFC per intrinsic family.
- Swift: the standard library declares operations over compiler-provided
  `Builtin` entities and `@_silgen_name` ABI entry points. ZOM copies the
  principle that the library, not the compiler, is the declarer of the public
  surface. ZOM avoids underscored name-spellings carrying ABI meaning: the role
  is an enum fact, so renaming a core function changes no backend behavior.
- Zig: `@`-prefixed built-in functions form a compiler-named callable
  namespace. ZOM avoids making builtins a callable compiler namespace, because
  then signatures are not checked as ordinary library declarations and user
  code can name compiler internals. ZOM intrinsics are ordinary declarations
  reachable only through normal name resolution.
- C and C++: `__builtin_*` functions and builtin extern declarations rely on
  header declarations duplicating compiler-trusted signatures with no
  structural cross-check. ZOM avoids signature drift by verifying the single
  core declaration against a session-owned role registry at checking time.
- Go: the compiler recognizes specific runtime functions by symbol name. ZOM
  avoids name-driven backend selection entirely; lowering dispatches on the
  role id carried by a verified fact.

The three common failures of this design space, and how ZOM answers them, are:
(1) header and compiler disagreeing on an intrinsic signature, answered by
structural verification against a role registry; (2) user code spoofing an
intrinsic by name or path, answered by DefId-bound identity plus the
`ToolchainComponent::Core` gate; (3) uncontrolled intrinsic proliferation,
answered by a closed unversioned role enum where each enumerator is added
behind an edition check and justified by its own RFC family.

## Guide-Level Explanation

After this RFC lands, a core contributor adds task support by writing ordinary
ZOM in `core/src/core/task.zom`. The handle is a generic class with one
private field, and its public method is a Move-receiver method whose body
calls a private compiler-backed function. A bare `this` receiver means Shared;
the `#[zom::param::move]` parameter attribute is the sole source of a Move
receiver, matching the existing `dyn_move_self_neg_01.zom` corpus spelling.

```zom
module task;

import core::marker::Copy;

// The one admitted handle width in the first slice. The TCB address is the
// handle value; it is never exposed as a user-named field.
class Task<T> {
  private handle: i64,

  // Consume the handle exactly once and block for the task result.
  public fn join(#[zom::param::move] this) -> T {
    return __zom_task_join(this.handle);
  }
}

// Compiler-supplied body. The declaration is the single source of truth for
// the signature; the role id, not the name, is how the compiler selects it.
// Module-level privacy stays implicit: an explicit `private fn` spelling is
// rejected by the parser, and no export makes these reachable by name outside
// the core package.
#[zom::intrinsic(role = task_spawn)]
fn __zom_task_spawn(entry: fn(i64) -> i64, argument: i64) -> Task<i64>;

#[zom::intrinsic(role = task_join)]
fn __zom_task_join(handle: i64) -> i64;
```

A user program sees only ordinary ZOM declarations and normal call
expressions.

```zom
fn compute(x: i64) -> i64 { return x * 2; }

fn entry() -> i64 {
  let task: Task<i64> = __zom_task_spawn(compute, 21);
  let answer = task.join();
  return answer;
}
```

The `join` body returns an i64-typed intrinsic call from a method declared
`-> T`. This is well-typed under ground per-instantiation checking: spawn is
the only producer and returns `Task<i64>`, so the sole constructible
instantiation substitutes `T = i64`, and generic bodies are checked per
instantiation through the existing substitution rail.

The `spawn` keyword accepted in RFC 0060 remains as surface sugar. The parser
lowers `spawn` to an ordinary call expression naming the declared
`__zom_task_spawn` function; from that point on it resolves through the same
name and identity path as any call and carries the same role fact, so the
keyword is not itself an intrinsic-selection mechanism and no HIR/MIR/LIR
layer treats it specially.

Users cannot declare intrinsics. An intrinsic attribute in a non-core package
produces a dedicated capability diagnostic explaining that intrinsic
declarations are restricted to the core toolchain component. A misdeclared
signature inside core, for example the wrong parameter width, produces a
source diagnostic through the established signature source-failure rail,
naming the role and the mismatched shape, not an internal invariant. A second
`join` on a moved handle is rejected through the move-then-reuse diagnostic
once the G4 receiver-move wiring emits the move event; the negative-Copy
marker proof and the join-once obligation are the earlier layers of the same
defense.

## Reference-Level Design

### R1. Intrinsic declaration syntax and the role enum's home

The chosen form is a qualified id-attribute on a body-less module function,
using the established `zom::` tool-attribute namespace (the existing
consumed tool-attribute root is `zom::` (qualified paths such as the spec's
`ffi::` example parse but are currently inert without a semantic consumer); no
`lang::` root exists):

```zom
#[zom::intrinsic(role = <role>)]
fn name(parameter-list) -> return-type;
```

Layering requires the role enum to live where the parser can see it. The
parser target cannot include checker-domain types, so the single canonical
enumerator table is `ast::CoreIntrinsicRole : uint8`, defined in the ast
generated payload domain alongside the existing parser-visible closed enum
`ast::Abi`. Binder and checker reuse the same ast enum; no second role table
is created. The parser maps source spelling to an enumerator exactly as
`parseExternAbi` maps ABI strings to `ast::Abi` and rejects unknowns with a
dedicated diagnostic. The first enumerators are `task_spawn = 0x01` and
`task_join = 0x02`. The enum is unversioned and closed; removing an
enumerator later fails the range check rather than leaving a silent gap.

- Two-segment `::` attribute paths are already accepted by the parser; only
  single-segment bare attributes pass the whitelist. No lexer token or
  keyword is added, and `ZomLexer.g4` is unchanged.
- The attribute argument must be the single key-value pair
  `role = <identifier>`. The parser resolves the identifier against the ast
  enum and rejects every other shape with a dedicated parse diagnostic.
- The attribute is valid only on a module-level body-less function. A body, a
  receiver, or a non-function target is rejected with a dedicated diagnostic,
  except that the existing target diagnostics ZOM2089 (attribute on a class,
  struct, or impl member) and ZOM2095 (receiver outside a method) keep firing
  first in their existing contexts, so no error is double-reported.
- The hand-written parser's acceptance and rejection are mirrored in
  `ZomParser.g4` as a PATTERN-001 tail action placed after the last terminal,
  never inside a gated predicate, with fixtures registered in the grammar
  runner's semantic predicate trigger matrix. PATTERN-002 and PATTERN-003
  impose no constraint because no new alternative or nested labelled sub-rule
  is introduced.

### R2. Identity establishment, trust anchor, and the verification pipeline

```mermaid
flowchart TD
    S[core .zom declaration with zom::intrinsic attribute] --> P[Parser: role spelling to ast::CoreIntrinsicRole]
    P --> A[AST: body-less FunctionDecl carries role word]
    A --> B[Binder: attribute fact to function DefinitionKey in core crate identity]
    B --> F[Checker: typed IntrinsicDeclaration fact binds role id to DefId]
    F --> R[Session role registry: structural signature verification]
    R --> G[ToolchainComponent::Core and edition gates in binder and checker]
    G --> C[Canonical codec: optional intrinsic field appended after ABI slot]
    C --> H[HIR/MIR/LIR dispatch on role id]
```

1. The parser only accepts enumerators of the closed ast enum, so an unknown
   or spoofed role cannot parse. The two parser-site text checks, recognizing
   the `zom::intrinsic` path spelling and mapping the role enumerator spelling
   to its tag, are keyword-class syntax dispatch. They are the only permitted
   text comparisons in the whole channel.
2. A body-less module function currently collapses into a `FunctionDecl` with
   an empty block, which downstream phases cannot distinguish from a function
   with an empty body. G0 therefore extends the AST schema with an explicit
   body-less payload word on `FunctionDecl` (regenerated through
   `scripts/codegen/gen_ast.py`, with the AST dumper, parser-coverage
   inventory, and spec chapters 16 and 17 updated in the same change). The
   binder reads this word together with the attribute list, which the
   definition inventory currently walks past, and binds the role to the
   function's verified `DefinitionKey`.
3. The checker normalizes the attribute into a typed fact: a
   `Maybe<IntrinsicDeclaration>` field appended to `CallableSignature` and to
   the binder `OverloadHeader`, carrying the ast role id and the declaring
   attribute's source location rather than the name or raw attribute. This is
   strictly stronger than the existing `zom::param::move` handling, which
   still recognizes an identifier by raw text in the binder and checker; the
   intrinsic channel must not add any new raw-text matching.
4. A session-owned role registry, following the
   `MarkerPolicyRegistryBuilder` / `VerifiedMarkerPolicyRegistry` /
   registry-revision ownership pattern and stored on the compiler session,
   maps each role id to its required contract. The contract combines a
   `TypeKeyPattern` over parameter and success types and the function `raises`
   shape (the existing pattern algebra covers types and raises) with closed
   enum fields for receiver mode, parameter modes, and effects, because
   `TypeKeyPattern` has no mode representation. A structural matcher over
   interned semantic types is new code built on the existing algebra; no
   exported matcher API exists today. Mismatch is a source failure on the
   `SignatureSourceDiagnostic` rail, never an invariant and never a name
   comparison.
5. Trust anchor and the RFC 0025 reconciliation. RFC 0025's
   `CoreRoleIdentityTemplate` and `CoreDistributionRecord` template machinery
   does not exist in code yet. This RFC declares the complete trust anchor to
   be the conjunction of (a) the `ToolchainComponent::Core` crate-identity
   gate, (b) the hashed core distribution identity, and (c) the
   compiler-owned, session-scoped role registry. The attribute-bound DefId is
   independently checked against the registry contract and the core crate
   identity; no user source can nominate a role. This is an explicit
   amendment of RFC 0025's template-construction text, recorded in this RFC
   and in the RFC 0025 change family, and it answers the RFC 0025 per-role
   checklist directly in each registry entry: memory effects, unwind
   behavior, constant-evaluation behavior (none of the task roles are
   const-evaluable), and the no-source-fallback proof (a role with no
   registry entry cannot be declared, and a role with no lowering body fails
   closed).
6. The component and edition gates fire in the binder and checker, never in
   the parser: the parser has no crate identity and no edition in its
   `LangOptions` booleans. The edition gate threads the existing
   `SemanticCompilerOptionsKey` into the signature facts build and
   verification inputs, which do not carry it today.
7. HIR, MIR, and LIR dispatch on the role id carried by the fact. No layer
   selects intrinsic behavior from a function name or symbol text; symbols
   remain emission payload and verifier input only, as they are for existing
   entry-point and link-domain checks.

### R3. Data structures and canonical codec

- `ast::CoreIntrinsicRole : uint8` is the single closed dense enum, defined
  in the ast generated payload domain, with the two task enumerators.
- The checker-side `IntrinsicDeclaration` is a small typed record holding the
  ast role id and the source location of the declaring attribute. Canonical
  header records carry no source locations, so the binder `OverloadHeader`
  field is the role id alone: `Maybe<ast::CoreIntrinsicRole>`. The location
  stays in the checker record for diagnostic projection and never enters a
  digest or canonical byte stream.
- `Maybe<ast::CoreIntrinsicRole>` is appended to `OverloadHeader`, and the
  checker-side `Maybe<IntrinsicDeclaration>` to `CallableSignature`, after
  the existing ABI slot, which is genuinely the last encoded slot on both
  records today. The change is strictly additive: one new optional trailing
  field, new enum enumerators, and the R2 body-less payload word. No
  existing node, field, or enumerator changes meaning or tag.
- Digest participation is fixed by definition, not left to implementation
  choice. The optional field encodes one presence byte, `0x00` for none and
  `0x01` for some, followed by the uint8 role tag only when present. Both
  bytes participate in the `OverloadHeaderDigest` and the
  `CallableSignature` canonical bytes under the same trailing-optional rule
  the ABI slot already uses, so two identical declarations always produce
  identical digest bytes regardless of source location. There is exactly
  one encoding of the field; no record may hash or omit it conditionally.
- The tripwire is the hand-authored stable binding schema and its
  self-test (`scripts/check-stable-binding-schema.py`, run inside
  repo-lint): G0 registers the field name, trailing position, and presence
  encoding in `compiler/binder/stable-binding-schema.def` in the same
  change, so any reordering, retagging, or second encoding fails the gate.
- The blast radius is digest-authority-wide, not record-local: every
  `Maybe` carries an explicit presence byte, so the append adds one byte to
  every header and signature encode and changes every
  `OverloadHeaderDigest` and `DefinitionKey` plus their fixtures. G0
  therefore updates all producers, consumers, and canonical fixtures in one
  change with no dual code path. The golden refresh has one accepted
  explanation per changed line: the appended presence byte for the new
  trailing field. Every pre-existing non-intrinsic record must show exactly
  one added `0x00` byte with all preceding bytes unchanged, asserted by a
  G0 test that decodes a golden record and checks the byte-length delta and
  the unchanged prefix; an indiscriminate re-record is not accepted. The
  re-encode verification pass rejects tampering automatically; raw
  attribute arguments are never encoded.
- No new checked-fact group is required for the declaration itself. The
  node-keyed spawn and join groups from RFC 0060 (`Spawn = 0x17`,
  `Join = 0x18`, the next free tags after the current 0x01-0x16 range) remain
  separate and are added in slice G3 with their own produce-and-verify
  symmetry.

### R4. Edition gating without codec epochs

There is no wire-version byte in the canonical codec and no per-feature
edition precedent. Edition and language booleans already feed the
`SemanticCompilerOptionsKey` that domains every revision digest.

- The intrinsic attribute is admitted only under the edition that introduces
  it. The gate is enforced in the binder and checker after the key is
  threaded into the signature build and verification inputs. Older contexts
  never produce the optional field, which encodes `none`, and cross-context
  records are never compared.
- A role added in a later edition appends an ast enum enumerator behind its
  own edition check. The intrinsic set therefore evolves with no
  compatibility discriminant and no epoch debt.

### R5. Marker behavior, the Move receiver, and the join-once obligation

The handle is non-Copy and join-once. This RFC introduces no marker grammar.
For the admitted `Task<i64>` instantiation, the core file carries the
concrete negative impl the parser and signature facts already accept:

```zom
impl !Copy for Task<i64>;
```

The marker proof engine records it as an explicit negative coherence fact, so
copy evidence is suppressed and non-Copy uses become move operands. Existing
negative-impl fixtures use non-generic subjects, so G1 adds an explicit
parse and signature-fact fixture for this exact negative-impl-over-
instantiated-subject shape; generic marker impls stay parser-rejected
(ZOM2101) until RFC 0062 replaces this concrete impl with a generic or
conditional form.

The Move receiver has exactly one source: the `#[zom::param::move] this`
parameter attribute, which normalizes to `ReceiverShape::Move`; a bare
`this` is Shared and can never consume the handle. The join-once defense is
layered. The negative-Copy proof exists from G1. The checker join-once
obligation is a straight-line syntactic fact over the task local, one
dominating join before scope end, matching the existing AST-structural
pre-pass architecture; every shape the block walk cannot prove, including
conditional joins, loop joins, and handles passed through parameters,
returns, or fields, fails closed with ZOM4095 and a condition-specific note.
The MIR move event for a Move-receiver call and its connection to the
ownership overlay are new G4 work; until then a receiver move is admitted by
the checker but drains at HIR, so the ZOM4056 move-then-reuse chain is
claimed only for the G4 end state.

### R6. Narrow generic handle-method opening

Only the method capability the core declaration needs is opened. The target
shape is a method with no method-level type parameters, a Move `this`
receiver, on a nominal with ground type arguments, returning the substituted
owner parameter type.

- G1, signature only: thread the owner nominal's generic keys into the
  method's type builder, the same threading the field and enum-variant paths
  already perform while methods currently see only method-level generics, so
  `public fn join(#[zom::param::move] this) -> T` publishes a
  `CallableSignature` with Move receiver and a parametric success type.
- G2, calls only: the generic receiver gates are triplicated across three
  parallel classifiers in the body checker (the enclosing-receiver check,
  the diagnostic name resolver, and `concreteMethodCallShape` with its Move
  rejection). All three gain one identical strictly guarded branch requiring
  ground nominal arguments zipped one-to-one to the nominal parameters, zero
  method generics, Move receiver, value parameters, and no raises or ABI
  modifier. Every other generic-method shape keeps draining ZOM4125, and G2
  contract tests assert both the admitted branch and the retained drain at
  all three sites.
- The guard's substitution hook is the existing
  `nominalTypeSubstitutions` helper plus `substituteType`: today
  `concreteMethodCallShape` returns an unsubstituted success type, which is
  correct only while owner generics are excluded; the admitted branch
  rewrites parametric success and parameter types with the ground arguments.
- The by-value aggregate carrier is extended, not reused unchanged. The
  existing `isByValueStructLocalArgument` admits only zero-generic-argument
  `Struct` owner locals in direct-call argument position, never a method
  receiver, and `concreteMethodCallShape` builds the receiver as a reference
  type today. The G2 branch extends the carrier to ground generic arguments,
  the `Class` kind, and receiver position under the same guard, constructing
  a by-value nominal receiver rather than flipping a reference mode.
- The operative monomorphization gate is named explicitly. A published
  monomorphized instance body is validated by `validateInstanceBody`, whose
  `BodyPredicateWalker` rejects non-scalar slots with
  `NonScalarCarrier (0x02)`, a separate predicate from its reference and
  borrow checks. The `Task<i64>::join` instance must present an i64-typed
  receiver slot holding the scalarized handle field, one i64 local, and an
  i64 result. A slot retaining the `Task<i64>` nominal binding type fails
  `NonScalarCarrier` because nominals carry no `primitiveKind`, so the MIR
  receiver lowering must scalarize the by-value receiver to an i64 slot; no
  mono instance today contains an all-scalar slot layout because aggregate
  shapes currently live only in concrete roots, which skip
  `validateInstanceBody`. G4 must demonstrate the scalarized slot layout
  passing `NonScalarCarrier`, or change the predicate as a separately
  reviewed decision. G2 also becomes the first
  producer of the currently dead `ReceiverAdjustmentStep::MoveValue (0x07)`.
- Full borrowed generic methods, method-level type parameters, and generic
  impl-head dispatch are explicitly out of scope and retain their current
  drains. A G2-admitted Move-self call originally drained at the HIR builder,
  which admitted only Shared and Mutable receivers; the G2 corpus test pinned
  that HIR-level drain to prove the new admission failed closed rather than
  aborting. The step-6 B2 keystone then opened the narrow return-position
  carrier: a Move call on an aggregate-initialized owner local lowers through
  HIR and MIR with one `MoveValue` step and a by-value nominal parameter,
  consuming the owner local as the call's sole move operand. Every other Move
  position (an uninitialized owner local, a discarded statement, a parameter
  receiver) retains the HIR-level capability drain, and the original corpus
  pin keeps asserting ZOM4099 for the uninitialized shape.

### R7. Lowering dispatch and inter-slice guards

The intrinsic role id is the sole lowering selector. Two closed exhaustive
switches own the mappings, so no future role can sprout a parallel symbol
table: the HIR-to-MIR task lowering maps the role fact to the MIR terminator
kind, and the MIR-to-LIR lowering maps the terminator kind to its
terminator-local symbol text, arity, and carriers, reusing the existing
`kMaxCallArguments = 3` bound that both task contracts fit. Symbol text
appears only as LIR payload.

The task IR artifacts are accepted RFC 0060 contracts, not implemented
constructs: MIR `TaskSpawn` and `TaskJoin` take the next free terminator
tags 0x08 and 0x09, the LIR `ExternCall` terminator takes 0x0c with
`LirVerificationFaultKind::ExternSymbolNotInRuntimeDomain = 0x13` and
`TranslationFaultKind::ExternCallContractMismatch = 0x0a`, `lir::Function`
gains a linkage field for the
private-linkage thunk, and LLVM gains the lazy extern path. They all land in
G4, alongside the monomorphization instance-cloner arms required because
`Task<i64>::join` is instantiated through RFC 0056's template-clone path and
the cloner's terminator switches are exhaustive.

The inter-slice drain is explicit rather than assumed. HIR shape
classification is purely AST-shape-based and would otherwise route a
module-level call to an intrinsic DefId through the ordinary direct-call
carrier, with the body-less callee excluded from the HIR and MIR function
sets and only a driver string backstop at the end. G3 therefore adds an
HIR-builder guard on the direct-call path: any call whose resolved callee
signature carries an `IntrinsicDeclaration` while no G4 task carrier exists
is rejected through the existing `rejectHirCapability`
`UnsupportedSourceConstruct` path with ZOM4099. G3 acceptance pins the drain
layer for both the spawn caller and the Move-self join call, and G4 deletes
the guard when the task nodes land.

### R8. Diagnostic contract

- ZOM2109 `UnknownIntrinsicRole`: the role identifier is not an enumerator of
  `ast::CoreIntrinsicRole`.
- ZOM2110 `InvalidIntrinsicArgument`: the attribute argument is not the
  single `role = identifier` pair. Condition notes distinguish positional
  arguments, attribute-level assignment, non-identifier right-hand sides,
  unknown or duplicated keys, missing arguments, and empty arguments.
- ZOM2111 `IntrinsicRequiresBodylessFunction`: the attribute sits on a
  function with a body or on a module item shape the intrinsic target does
  not allow. ZOM2089 and ZOM2095 keep their existing precedence for member
  placement and illegal receivers.
- Intrinsic declaration outside the core component: a checker capability
  diagnostic naming the core-toolchain restriction.
- Role signature mismatch: a signature source-failure diagnostic naming the
  role and the mismatched parameter, receiver, mode, or return shape,
  emitted through the `SignatureSourceDiagnostic` rail.
- All retained generic-method drains keep ZOM4125; spawn and join admission
  failures keep ZOM4095 with condition-specific notes, and the pre-G4
  intrinsic-call drain is ZOM4099. No generic unsupported catch-all is
  introduced. Every new catalog entry is covered by the repo's diagnostic
  coverage gate, which fails if a new code lacks tests.

### R9. Forward fit with RFC 0062 and RFC 0063

The channel and the method opening must be judged separately.

- Intrinsic declaration channel, reusable as-is. `Sender<T>` and
  `Receiver<T>` are generic core handles whose send and recv operations are
  private intrinsics wrapped by public methods: the ast role enum gains
  `channel_send` and `channel_receive` enumerators behind their own edition
  check, with new session registry entries and no channel-specific
  mechanism. Atomics are a family of intrinsic free functions parameterized
  by integer width, declared in core with role ids and no per-operation
  syntax. Futex wait and wake are the lowest-level private intrinsic
  declarations that channel and mutex wrappers call.
- Marker grammar, not part of this channel. RFC 0062 replaces the concrete
  negative impl with generic and conditional marker forms and owns the
  `Send`/`Sync` derivation that supersedes the temporary spawn whitelist.
- Method opening, deliberately insufficient alone. RFC 0063's public channel
  and mutex APIs use borrowed generic receivers such as
  `fn send(this: &Sender<T>, ...)` and `Mutex::lock()` over
  `&Mutex<T>`. Borrowed generic receivers keep draining ZOM4125 under this
  RFC, so RFC 0063 needs its own method-widening slice; the Move-self
  opening here is the minimal shape Task requires and is not claimed as
  general. That future slice is not a second opening: R10 fixes the
  receiver vocabulary and the additive guarantee now, so RFC 0063 adds
  normalization arms and guard branches over existing enum values with no
  AST, wire, or codec migration. If a later need cannot be expressed as a
  declared signature plus a role-verified compiler body, that is a signal
  the channel itself is incomplete and must be revised in a new RFC rather
  than special-cased.

### R10. Receiver-mode vocabulary and the one-shot extension guarantee

The receiver-mode vocabulary is defined completely in this RFC while G0 and
G2 implement only the Move arm. The three values already exist as canonical
enums with stable tags: the binder `ReceiverShape` encodes
`Shared = 0x01`, `Mutable = 0x02`, and `Move = 0x03` in the generated
canonical header schema, and the checker `ReceiverMode` carries the same
three values plus `Static`; `ParameterMode` already models
`Value`, `Move`, `SharedReference`, and `MutableReference` for ordinary
parameters. No new receiver enumerator is introduced by this RFC or needed
by RFC 0063.

The single attribute namespace for explicit parameter and receiver modes is
`zom::param`. Its full closed vocabulary is normative from G0:

| Spelling | Canonical value | Receiver semantics | Implemented for generic methods |
|---|---|---|---|
| `#[zom::param::move] this` | `ReceiverShape::Move` | by-value consuming receiver; the handle is moved and a second use reaches the move-then-reuse rail | G1 signature, G2 calls, G4 move event |
| `#[zom::param::shared] this` | `ReceiverShape::Shared` | shared borrow, equivalent in canonical value to a bare `this` on a non-mutating method | deferred; keeps draining ZOM4125 on generic methods |
| `#[zom::param::mut] this` | `ReceiverShape::Mutable` | mutable borrow, equivalent in canonical value to `this` on a `mutating fn` | deferred; keeps draining ZOM4125 on generic methods |

The implicit defaults are unchanged and stay the preferred spelling for
ordinary methods: bare `this` normalizes to Shared and the `mutating fn`
receiver to Mutable. The explicit attributes are opt-in spellings of those
same canonical values, so the vocabulary can never produce a fourth
canonical mode. Intrinsic declarations are receiver-less module functions,
so this vocabulary is orthogonal to the intrinsic channel and its codec.

The additivity guarantee is structural and is a G0 acceptance item:

1. AST: qualified attribute paths already parse generically into the
   existing `AttributePath` and argument nodes. The two deferred spellings
   need no new node kind, payload word, or grammar production; an
   unrecognized `zom::param::<mode>` path is ordinary inert attribute
   syntax until a normalization arm consumes it.
2. Binder: receiver normalization is a closed exhaustive switch over the
   three spellings and the implicit defaults. The deferred work adds two
   arms that map onto existing `ReceiverShape` enumerators; it changes no
   record shape.
3. Canonical codec: tags 0x01 through 0x03 already encode the complete
   vocabulary and are covered by the stable binding schema tripwire.
   Enabling Shared or Mutable generic receivers changes zero bytes in the
   schema definition and requires no digest migration, because the values
   already occur in non-generic method headers today.
4. Checker: the G2 guarded branch is specified over `ReceiverMode` values;
   the RFC 0063 widening admits the two borrowed values inside the same
   guard structure rather than introducing a parallel method path.

G0 proves the guarantee with a schema test asserting the three canonical
tags are stable and exhaustive over the attribute vocabulary, and a
negative test that an unknown `zom::param` member cannot normalize to any
`ReceiverShape` value.

## Repository Impact

| Area | Paths | Owner |
|---|---|---|
| Intrinsic attribute grammar, ast role enum, body-less FunctionDecl schema, role diagnostics, spec grammar artifacts | `compiler/parser/**`, `compiler/ast/**`, `docs/spec/ZomParser.g4`, `docs/spec/chapters/16-attributes-and-annotations.md`, `docs/spec/chapters/17-grammar-reference.md` | `lexer-parser` |
| Binder attribute association, intrinsic facts and codec, owner-generic signatures, generic call gates, role registry, marker and join-once facts, edition threading | `compiler/binder/**`, `compiler/checker/**`, `compiler/type/**`, `compiler/identity/**` | `binder-checker` |
| Role-driven HIR/MIR/LIR dispatch, inter-slice HIR guard, ExternCall, mono cloner arms, LLVM lazy extern and link plan | `compiler/hir/**`, `compiler/mir/**`, `compiler/mono/**`, `compiler/lir/**`, `compiler/backend/**` | `ir-backend` |
| Core task declarations, core distribution enumeration and digest, ownership and marker semantics, runtime ABI boundary | `core/**`, `cmake/utils/core-library.cmake`, `tests/cmake/verify-core-source-install.cmake`, `tests/unittests/compiler/driver/core/**`, `libraries/zc/**`, `runtime/**` | `runtime-memory` |
| Spec and design-note alignment for intrinsics, generic methods, and join semantics | `docs/spec/chapters/12-generics.md`, `docs/spec/chapters/14-memory-management.md`, `docs/spec/chapters/16-attributes-and-annotations.md`, `docs/spec/chapters/17-grammar-reference.md`, `docs/design/**` | `spec-audit` |
| ztest, lit, grammar-oracle and native-run gates, RFC lint, repo lint, formatting | `tests/**`, `scripts/**` | `verification` |

## Security And Safety Impact

- The intrinsic channel widens no user capability. The
  `ToolchainComponent::Core` gate means user packages can only call declared
  intrinsics, never define them, and the closed ast role enum means no
  declaration can name an unintended compiler body.
- Identity binding to a DefId inside the core crate identity eliminates name
  or path spoofing, the classic intrinsic attack surface. Structural
  signature verification prevents an ABI mismatch between declaration and
  compiler body from reaching code generation, and the parser-site text
  checks are the only text comparisons the channel permits.
- The TCB address remains a private field and is never exposed as a
  user-named place, so user code cannot forge or inspect a task handle.
- The join-once obligation, the negative-Copy proof, and the G4 receiver-move
  event prevent double reaping and double futex waits on the same child TID;
  the runtime itself munmaps the single task mapping exactly once, so a
  double join would touch unmapped memory and the layered checks exist to
  reject it before code generation.
- The kernel attack surface is unchanged: clone, futex, and exit are the
  exact syscalls and seccomp posture accepted in RFC 0060. This RFC adds no
  syscall, no foreign symbol domain, and no unsafe block beyond what that
  RFC admitted.

## Drawbacks And Risks

- An attribute is visually less prominent than a dedicated keyword. The
  qualified `zom::intrinsic` path, the body-less function requirement, and
  dedicated diagnostics make the intent locally explicit without lexer churn.
- The G1 and G2 checker changes touch signature building and three
  synchronized method-call classifiers. The strict shared guard, the
  three-site contract tests, and the retained drains limit the admitted
  shape, and the existing ZOM4125 lit matrix pins every rejected shape.
- Appending the codec field changes digest authority across every header and
  signature fixture. The change is append-only, covered by mandatory
  encode-verify tamper and missing-field tests, and lands with all producers
  in one G0 change, but it is the reason G0 is a full-gate slice.
- The `NonScalarCarrier` predicate is the residual monomorphization risk for
  the join instance. The expected scalarized slot layout is named in R6; if
  it cannot pass, the predicate change becomes its own reviewed decision
  rather than a silent widening.
- The role registry centralizes intrinsic knowledge in the compiler. That is
  the intended TCB boundary, and RFC 0025 already requires a separate
  accepted RFC family per intrinsic set, which prevents ad-hoc growth.
- The Move-only generic method does not serve RFC 0063's borrowed-receiver
  APIs. R9 states this honestly; the borrowed-method widening is deferred to
  RFC 0063's own slice rather than over-generalizing now.

## Alternatives Considered

- New intrinsic ABI on an extern block, `extern "zom-intrinsic" { ... }`: the
  ABI rails exist end to end, but extern items reject generics, cannot be
  methods or carry a receiver, and an ABI enum has no id field, so two
  intrinsics under one ABI are distinguishable only by name. It also conflates
  foreign symbol import with compiler-provided bodies.
- An `intrinsic fn` keyword: reintroducing the removed token forces lexer,
  grammar, AST node, spec, and generated-table churn and supersedes the RFC
  0025 decision to define intrinsic syntax in one complete RFC. The attribute
  form delivers the same identity guarantees without keyword reservation.
- A compiler-owned synthetic Task type with no core declaration: the body
  checker's const identity authority cannot mint DefIds, and the marker
  authority cannot attach a negative-Copy proof to a nominal with no parsed
  impl. Beyond those hard blockers, it inverts ownership by making the
  compiler hold a core-library type's identity, and it would need repeating
  per concurrency type instead of providing a channel. This was D273 option
  C, formally withdrawn in D274.
- Parser accepts any role identifier and leaves rejection entirely to the
  checker: rejected because it loses the closed-enum parse guarantee and
  pushes malformed-argument diagnostics away from the syntax that produces
  them; the ast-domain enum gives parser-time rejection with no dependency
  inversion.

## Compatibility And Rollout

All internal contracts are unversioned; there is no forward-compatibility
surface. Rollout follows the G0 through G4 slice plan in the Implementation
Plan, each slice append-only and independently revertible, and the slices
land as one tracked family with no slice resting on the main branch while an
enumerator lacks a producer.

- G0 appends parser, AST, binder, fact, and codec machinery with no lowering
  body, so observable behavior is unchanged until a role is actually admitted.
- Generated artifacts are regenerated inside the slice that changes their
  source through the real generators, `scripts/codegen/gen_ast.py` and
  `scripts/generate-canonical-header-syntax-schema.py`, whose `--check`
  freshness gates run in repo lint; there are no generated parser tables.
- Conformance snapshots are refreshed only where a specifically admitted
  shape changes output; all retained drains keep their current diagnostics.
- Reverting a slice restores the prior drains because every addition is an
  appended optional field or an edition-gated enum enumerator; no data
  migration is involved.
- The D273 reconciliation is explicit. This RFC retires the D273 option-C
  decision, its condition-2 single intrinsic registry sketch, and the
  follow-up text in RFC 0060 that assigned the synthesized-nominal deletion
  to RFC 0062; RFC 0060 follow-up 6 is amended so RFC 0066 owns the
  nominal and join-intrinsic replacement while RFC 0062 keeps only marker
  grammar. The D273 condition-3 fact wire shape is reused unchanged in G3.

## Documentation And Teaching Plan

- `docs/spec/chapters/16-attributes-and-annotations.md` gains the
  `zom::intrinsic` syntax, the closed role enum, the core-only restriction,
  the namespace rule confirming `zom::` as the tool-attribute root, and the
  normative `zom::param` receiver-mode vocabulary from R10 with the two
  deferred spellings marked as reserved canonical values rather than
  implemented generic-method arms.
- `docs/spec/chapters/17-grammar-reference.md` gains the matching EBNF
  production and the body-less function distinction; `ZomParser.g4` gains
  the mirrored PATTERN-001 action and is verified together with the grammar
  reference and lexical chapter through the spec-alignment skill.
  `ZomLexer.g4` needs no change and the chapter must say so explicitly.
- `docs/spec/chapters/12-generics.md` documents the owner-generic
  Move-receiver method opening and its retained drains;
  `docs/spec/chapters/14-memory-management.md` documents the
  receiver-move and join-once semantics if the chapter owns that surface.
- A language design note under `docs/design/language/` explains the
  intrinsic channel, distinguishing implemented roles from
  accepted-but-unimplemented ones and naming the live builder, verifier,
  and publisher per the design-note rules.
- `core/src/core/task.zom` carries doc comments stating the wrapper
  contract and the private status of the intrinsic functions.
- The diagnostic catalog gains ZOM2109 through ZOM2111 and the checker
  capability and signature-mismatch entries alongside the existing ZOM4095,
  ZOM4099, and ZOM4125 notes.
- RFC 0060's guide section is updated to show the core-declared `Task<T>`
  shape. A per-release CHANGELOG entry records the user-visible channel; no
  migration prose is added to normative spec chapters.

## Operational Readiness

No new CLI surface, daemon, or CI job is introduced. The existing repo-lint
suite gains no new script but several of its guards are directly in the
critical path of G0 and G3: the stable binding schema check, diagnostic
coverage, spec alignment, parser coverage, and the AST and canonical schema
freshness checks. The runtime operational posture, syscall set, and required
symbols are unchanged from RFC 0060. An intrinsic call lowers to one admitted
extern call with no hot-path allocation, so there is no performance
regression surface. Ongoing ownership of the role registry sits with the
compiler team through the RFC process: every new enumerator requires an
accepted RFC family and an edition gate, enforced by review and by the
closed enum's compile-time exhaustiveness rather than runtime tooling.

## Acceptance Criteria

- This RFC introduces no new `scripts/check-rfc.py` findings and its README
  index row matches its frontmatter; pre-existing failures in RFCs 0048,
  0054, 0057, and 0059 are tracked separately and are not caused by this
  change.
- G0: parser ztests and grammar-oracle yml fixtures for role accept and
  reject, the body-less `FunctionDecl` schema round-trip, fact codec
  round-trip with tamper and missing-field rejection, a golden-prefix test
  asserting every pre-existing record gains exactly one `0x00` presence byte
  with all preceding bytes unchanged, the stable binding schema tripwire
  registering the trailing field, the R10 exhaustive-tag and
  unknown-`zom::param` tests, and a test proving a
  non-core package cannot carry the intrinsic attribute.
- G1: a signature-facts ztest asserting Move receiver and parametric success
  type for `Task<T>::join`, the negative-impl-over-instantiated-subject
  fixture, and unchanged pre-existing signatures.
- G2: body-checker contract tests at all three gate sites for the admitted
  Move-self call and every retained ZOM4125 drain, a test pinning the HIR
  ZOM4099 drain of the admitted shape, the first `MoveValue (0x07)`
  producer, and the join-once ZOM4095 note matrix.
- G3: builder and verifier symmetry ztests for the 0x17 and 0x18 fact
  groups, the full compile-fail whitelist matrix, and an HIR-builder guard
  test proving intrinsic callees drain ZOM4099 before G4.
- G4: native-run packages with asserted exit codes, object-emission width
  evidence, symbol-domain fault tests, and a `NonScalarCarrier` passing
  slot-layout demonstration for the join instance, all driven by role id
  with no selection by function name in binder, checker, HIR, MIR, or LIR.
- A repository search shows the only intrinsic-related text comparisons are
  the two parser-site syntax checks named in R2; no other phase matches a
  role, function name, or path string.
- Spec chapters, grammars, and implementation agree as verified by the
  spec-alignment skill.

## Implementation Plan

1. G0, channel plumbing, full gate: ast role enum and parser role validation
   with ZOM2109-ZOM2111, the body-less `FunctionDecl` schema extension and
   generated-table refresh, binder attribute-to-header association, the
   typed `IntrinsicDeclaration` field with core-only and edition gates and
   the threaded options key, the optional codec fields, the stable binding
   schema tripwire entry and digest/fixture rebuild with per-line golden
   justification, the R10 receiver-vocabulary schema test, and the G0 test
   set. No role has a lowering body.
2. G1, owner-generic method signatures, light gate: thread owner nominal
   generic keys into the method type builder and publish the Move-receiver
   parametric signature, with the negative-impl instantiation fixture.
3. G2, narrow Move-receiver calls, light gate: the synchronized guarded
   branch at all three classifiers, the substitution rewrite, the
   by-value carrier extension, the `MoveValue` producer, the retained-drain
   tests and the pinned HIR drain, plus the join-once obligation facts and
   notes.
4. G3, spawn and join checked facts, full gate: the 0x17 and 0x18 fact
   groups with canonical codecs, the i64 whitelist, same-module
   non-capturing callee rules, the condition-specific ZOM4095 matrix, and
   the explicit HIR intrinsic-callee guard.
5. G4, task IR lowering, full gate: HIR task nodes with fact cross-checks
   and guard removal, MIR TaskSpawn and TaskJoin with codec, ownership, and
   mono cloner arms, LIR ExternCall with linkage and faults, LLVM lazy
   externs and the entry thunk, the `NonScalarCarrier` slot proof, and
   native-run evidence.
6. Land `core/src/core/task.zom`, adding it to every explicit core
   distribution enumeration (`cmake/utils/core-library.cmake`,
   `tests/cmake/verify-core-source-install.cmake`, and the driver test
   fixture input list), regenerate the core distribution digest, and
   complete the RFC 0060 D273 reconciliation in the same change family.

## Test Plan

- Build: `cmake --preset sanitizer` and `cmake --build --preset sanitizer`
  stay green after every slice, with long builds started as background jobs.
- Gate tiers: G0 and G3 change canonical codecs and identity surfaces, so
  each runs the cross-layer gate, full `ctest --preset default`, full
  corpus parity, and `bash scripts/run-repo-lint.sh`, at the slice
  boundary. G1 and G2 are checker-local with zero codec, MIR, LIR, or ABI
  change and use directed red-to-green ztests plus scoped lit, sharing the
  full sweep at the family close. G4 uses the full gate.
- Unit tests, written red-first: new ztests for role parsing, the body-less
  schema, intrinsic fact normalization, codec produce-verify symmetry
  including tamper cases, the core-component gate, owner-generic
  signatures, the three-site guarded call branch, and spawn/join fact
  symmetry; run with `ctest --preset default -L unittest`.
- Lit tests: parse accept and reject cases for the attribute, non-core
  rejection, signature mismatch diagnostics, the retained ZOM4125 drains,
  and the ZOM4095 compile-fail matrix; new expectations are generated with
  `python3 tests/tools/regen-lit.py` and its mandatory human diff review;
  run with `ctest --preset default -L lit`.
- Grammar oracle: the ANTLR grammar suite carries the
  `conformance;conformance-grammar;grammar` labels and is not part of the
  lit label, so G0 adds ACCEPT and REJECT yml fixtures under
  `tests/conformance/expectations/grammar/16-attributes/` and runs
  `ctest --preset default -L conformance-grammar` as a named per-slice
  gate.
- Conformance: corpus parity snapshots are refreshed only for admitted
  shapes, and the pre-gate sweep covers all four channels, conformance,
  driver and session ztests, native-run `--run-case`, and object-emission
  `--case` and `--reject-case`. When G3 admits spawn the
  `reject-spawn-consumer` sentinel's diagnostic comment is refreshed to the
  new HIR ZOM4099 drain; the reject-case itself is re-aimed at the next drain
  in G4 when it would otherwise flip green, rather than being deleted.
- Generated files: `gen_ast.py --check` and
  `generate-canonical-header-syntax-schema.py --check` pass inside
  repo-lint with no unrelated generated diff.
- Format and RFC lint: `python3 scripts/check-format.py` and
  `python3 scripts/check-rfc.py` both pass with no new findings.
- Native evidence: in G4, `zomc run` packages assert exit codes and object
  emission confirms the admitted symbol and width contracts. Native tests
  are behind the LLVM backend enablement, runnable only on Linux x86-64,
  and fixture package names stay within the target-name length limit.

## Open Questions

- Non-blocking follow-up for the G0 slice review: confirm the qualified-attribute form as final over a future keyword, given RFC 0025 requires intrinsic syntax to land in one complete change.
- Non-blocking follow-up for the G3 spawn-fact slice: decide whether `spawn` remains surface sugar over the declared spawn intrinsic or the keyword is removed in favor of a direct intrinsic call.
- Non-blocking follow-up owned by RFC 0063: schedule the Shared and Mutable generic-receiver arms over the R10 vocabulary, whose tags and additive guarantee are already fixed.

## Status History

| Date | Status | Notes |
|---|---|---|
| 2026-11-16 | DRAFT | Initial draft after D274 withdrew the compiler-owned Task direction; declaration-level intrinsic channel with narrow generic handle-method opening. |
| 2026-11-16 | REVIEW | Six fresh-context owner reviews returned REQUEST-CHANGES with 12 MAJOR findings; revised in one pass and recorded in the review tracker. |
| 2026-11-16 | ACCEPTED | All six owners returned APPROVE in round 2; final non-blocking NIT wording fixes applied. |
| 2026-11-16 | ACCEPTED | D277-directed amendment: R3 fixes the digest participation rule, golden-prefix test, and stable-schema tripwire; new R10 fixes the complete Move/Shared/Mutable receiver vocabulary and the no-migration additive guarantee as a G0 acceptance item. |
| 2026-11-23 | ACCEPTED | G4 implementation complete: task IR lowering across HIR nodes, MIR `TaskSpawn`/`TaskJoin` terminators with codec, ownership, and monomorphization arms, LIR `ExternCall`, and LLVM lazy extern; the native spawn/join consumer runs end to end. Capability-to-test mapping and the boundary gate are recorded in `0066-g4-handoff.md` (G4 closure). |
| 2026-11-23 | ACCEPTED | Tracking surface re-converged: the `implementation:` field points at the review tracker's Implementation Tracker section, which maps G0-G4 and the core-distribution landing to landed commits and tests, and `python3 scripts/check-rfc.py` reports zero findings for this RFC (global run exits 1 only for unrelated RFCs 0048/0054/0057/0059). |
