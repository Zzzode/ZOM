# Monomorphized Instance Set

Updated: 2026-12-14

## Authority And Status

| Field | Value |
|---|---|
| Authority | Non-normative compiler implementation guide |
| Coverage | RFC 0056 stages 3-4: the verified monomorphization fixpoint and its native scalar instance-call slices (identity, joined multi-instance, and generic integer binary) |
| Governing decisions | [RFC 0056](../../rfc/0056-generic-function-monomorphization.md) |
| Production implementation | [`mono/instance-cloner.h`](../../../compiler/mono/instance-cloner.h), [`mono/instance-fixpoint.h`](../../../compiler/mono/instance-fixpoint.h), [`mono/instance-set.h`](../../../compiler/mono/instance-set.h), [`mono/instance-set-builder.h`](../../../compiler/mono/instance-set-builder.h), [`ir/instance-identity.h`](../../../compiler/ir/instance-identity.h) |
| Session stage | phase `0x0a` inside `CompilerSession::checkSources()`, immediately after executable MIR verification |
| Native verification | [`tests/unittests/compiler/mono/`](../../../tests/unittests/compiler/mono/), [`tests/unittests/compiler/ir/instance-identity-test.cc`](../../../tests/unittests/compiler/ir/instance-identity-test.cc), `tests/integration/core-library/generic-identity-consumer/`, `tests/integration/core-library/generic-multi-instance-consumer/` |

The monomorphized instance set is the post-executable-MIR artifact that turns
parametric generic templates into concrete functions. One independently
verified `VerifiedMonoInstanceSet` is published per ordinary module in the same
`checkSources` transaction as the executable MIR wrappers. A module with zero
Instance edges publishes a valid empty set.

## Template And Instance Distinction

Generic functions remain Source-owned parametric `MirFunction` values in the
source Built MIR module. They are never members of the instance set and never
reach the LIR/object presented set (their carriers contain unbound type
parameters). Only a call edge carrying
`MirCallableIdentity::Instance(ir::InstanceId)` demands an instance.

Each `MonoInstance` pairs:

- its canonical `ir::InstanceId { DefId, CanonicalSubstitutionId, WitnessArgumentsId }`;
- a cloned post-elaboration `MirFunction` body with every `SemanticTypeId`
  carrier rewritten through `type::semantic::substituteType`;
- the length-framed instance identity bytes (the sort key);
- the span of the root call edge that first demanded it.

Instances are cloned from the post-drop/coroutine-elaboration verified
executable MIR template, so no instance silently skips cleanup elaboration.
For the admitted slice elaboration on a scalar template is a no-op, which the
ownership-triviality predicate independently enforces.

## Builder, Fixpoint, And Ordering

Before assigning substitution handles, the body checker encodes each call's
ordered parameter keys and resolved types with `CheckedFactsCanonicalCodec`.
It retains each call index while sorting the records by their encoded bytes.
Equal records share one slot in the frozen store. Unused parameters still
participate in the key. When the module also contains concrete-to-dyn
erasure, the empty generic witness sorts before the nonempty erasure record.
Scalar calls share the empty witness handle. Erasure steps refer to the
concrete evidence.

`MonoInstanceSetBuilder` collects instances from the non-generic Source roots
(the same "every bodied definition" set the backend lowers). Worklist order is
deterministic function/block/terminator order; newly appended instances are
rescanned FIFO. A previously seen instance is shared, so two calls with the
same substitution produce one specialization and same-substitution recursion
stays ordinary recursion. Final artifact order is a byte sort over the
expanded identity frames. Roots follow the verified MIR function order.

The evidence provider interface (`MonoEvidenceProvider`) isolates the fixpoint
core from session storage: production supplies repository-backed substitution
and witness records and post-elaboration templates; component tests install
hand-built evidence so the fixpoint, guards, and predicates are exercised
without forging a sealed session artifact.

## Independent Verifier Predicates

`MonoInstanceSetBuilder` runs a single bounded fixpoint. `MonoInstanceSetVerifier` checks
the originating MIR, unique in-context instance identities, and closure of
root and instance call targets using a transient membership table. Checks
over the reachable bodies enforce these properties:

1. no residual carrier references any of the callee's generic parameter keys;
2. every substitution argument and every value parameter independently
   resolves to `i32`, `i64`, or `bool`. Results and temporary storage can
   also carry Unit. Each scalar instance must have an empty witness set.
3. The body excludes Reference and RawPointer carriers, BorrowCreation,
   and UnsafeScopeBoundary statements. Each call edge carries
   `MirCallEffect::noActivation()`. Deinitialization is limited to an entire
   temporary.
4. template lineage: each body owner names its source template in the
   originating checked MIR;
5. edge keys and arity: each Instance edge's substitution parameter keys and
   count equal the callee's ordered generic parameters and resolve to a member
   instance (edge closure);
6. identity frame ordering and the fixed instance-count bound;
7. parametric arithmetic legality: an arithmetic rvalue admitted by a generic
   template body is re-validated on the substituted body. Its operator must be
   one of the integer arithmetic, shift, or bitwise operations the LIR
   arithmetic slice emits (exponentiation stays excluded) and its substituted
   result type must be `i32` or `i64`; arithmetic instantiated at `bool` or
   any other carrier rejects with `UnsupportedSourceConstruct` (ZOM4099).

## Recursion And Resource Limits

`IrFailureKind::RecursiveInstantiation` (ZOM6010) identifies a chain in
which the same definition demands a different substitution. Component tests
exercise this guard with a hand-built provider. The checker rejects generic
calls inside generic bodies with ZOM4099.

The builder charges each distinct instance once. A module has a budget of
256 instances and 1,048,576 substituted type slots. Independent type
parameters multiply the possible substitutions even when the body does
not use all of them. A demand that exceeds either limit produces
`IrFailureKind::InstantiationBudgetExceeded` (ZOM6011) at its call site.

A non-scalar, non-trivial, or edge-malformed instance is a capability rejection
(`UnsupportedSourceConstruct` projected to ZOM4099) owned by the instance; an
identity or codec fault is an invariant rejection, never a silent partial
publication.

## Determinism

The fixpoint applies the substitution-node budget during construction.
Published instance frames stay in canonical sort order and determine
stable native symbols. The session test verifies frame equality across
independent builds.

## Consumers And Dump Surface

The native object path in `zomc` passes the verified concrete bodies and
identity frames to `MirToLirLowering::lowerModule`. The lowerer indexes
source functions by definition and instances by full `InstanceId`. Each
`Call` resolves its identity while lowering its block. All edges to the
same instance select one emitted body and unresolved edges produce a
lowering failure. Each concrete body uses the same construct-level
lowering as a source function.

Current native fixtures exercise scalar instances returned by a caller
or written into a local initializer, plus arithmetic over substituted
integer parameters. Source admission controls other positions and types.

### Instance symbols

The instance callee is emitted under a derived, content-addressed symbol from
`ir::deriveMonoInstanceSymbol`: `zom.mono.<definition-key hex>.<digest>`. The
digest is SHA-256 over the length-framed substitution record followed by
the length-framed witness record. An empty witness set contributes its
encoded entry count. Ordinary functions and the reserved `zom.module_init`
entry use separate names. Distinct substitutions of one function have
distinct digests. The native lowerer resolves each call to the proper
instance using its explicit identity. The LIR verifier checks the referenced
function index and its carriers. Independent object-emission runs exercise
symbol determinism.

### MIR dump

`zomc compile --dump-mir` renders, after the per-module source function
records, one deterministic instances section per module: for each instance in byte-sorted identity order, the derived symbol, the
length-framed identity, and the substituted body encoded on demand.
Generic parametric templates stay in the source function section; instance
symbols never participate in `zom.module_init` entry selection.

### Native acceptance

`tests/integration/core-library/generic-identity-consumer/` is the direct-
return native fixture: `fn identity<T>(value: T) -> T { return value; }`
called as `identity(42)` from a parameter-free entry. It is registered as a
`native-run-cli` run case (exit 42) and as both an object-emission case and a
cross-process deterministic-object case in `object-emission-cli`.

`tests/integration/core-library/generic-initializer-consumer/` is the
initializer-position fixture (`let y = identity(42); return y;`), registered as
a run case (exit 42) and an object-emission case. Both positions use the
same instance identity lookup.

`tests/integration/core-library/generic-i64-consumer/` is the i64 carrier
fixture (`identity<i64>(42)` in direct-return position), registered as a run
case (exit 42) and an object-emission case. LIR and LLVM derive the 64-bit
width from the semantic carrier. The runtime entry shim passes the low 32
bits to the process exit convention. A typed i64 local supplies its own
carrier for inferred and explicit calls. An unsuffixed integer literal in a
generic position cannot infer i64 from the caller's return type.

The [multi-instance fixture](../../../tests/integration/core-library/generic-multi-instance-consumer/src/main.zom)
has three parameter-free roots. The first and last pass i64 locals to
`identity`, once with inference and once with an explicit argument. The
middle root calls `identity(42)` at i32. The native run checks exit 42.
The object test checks two independent emissions for byte equality.
The [scalar instance check](../../../tests/conformance/expectations/hir/12-generics/generic_scalar_instances.check)
follows the local reads, call destinations, and returns through HIR and MIR.
The [mixed witness check](../../../tests/conformance/expectations/hir/12-generics/generic_dyn_witness.check)
pairs a concrete erasure with a scalar instance call in the same module.

`MonoSession.genericAndErasureWitnessesResolveToTheirOwnRecords` checks the
typed witness handles and their contents.
`MonoSession.reversedScalarRootsCallTheirOwnResultTypes` follows the MIR
substitution at each call through to the verified LIR symbol.
`MonoSession.repeatedSubstitutionSharesItsTargetAcrossAnUnusedArgumentChange`
checks that two calls share one target across an intervening change to an
unused argument.

### Generic integer binary instances

A free generic function whose body is one arithmetic binary over two
parameters sharing one type-parameter key (`fn add<T>(a: T, b: T) -> T {
return a + b; }`) is admitted by the body checker's parametric arithmetic
predicate. The template body cannot name a concrete machine carrier, so the
checker proves only the parametric shape (two callable parameters, one shared
type-parameter key owned by the enclosing generic, an arithmetic operator);
operator legality is deferred to predicate 7 above and decided independently
on every substituted instance.

The resulting instance body contains an arithmetic assignment and a scalar
return. Module lowering translates the assignment and resolves the caller's
edge to the concrete instance symbol. Native execution tests assert the
arithmetic result.

`tests/integration/core-library/generic-binary-consumer/` is the native fixture
(`add(40, 2)` exits 42), registered as a run case and an object-emission case.
`generic_arithmetic_body_pos_33.zom` pins the clean template/instance path and
`generic_arithmetic_bool_carrier_neg_35.zom` pins the `add<bool>` drain as
ZOM4099 at the call site. Arithmetic over a type-parameter/local mix, two
different keys, nested binary operands, and exponentiation stay outside this
slice.
