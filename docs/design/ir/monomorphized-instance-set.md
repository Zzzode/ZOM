# Monomorphized Instance Set

Updated: 2026-12-05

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

`MonoInstanceSetBuilder` collects instances from the non-generic Source roots
(the same "every bodied definition" set the backend lowers). Worklist order is
deterministic function/block/terminator order; newly appended instances are
rescanned FIFO. A previously seen instance is shared, so two calls with the
same substitution produce one specialization and same-substitution recursion
stays ordinary recursion. Final artifact order is a byte sort over the
expanded identity frames; roots keep source order.

The evidence provider interface (`MonoEvidenceProvider`) isolates the fixpoint
core from session storage: production supplies repository-backed substitution
and witness records and post-elaboration templates; component tests install
hand-built evidence so the fixpoint, guards, and predicates are exercised
without forging a sealed session artifact.

## Independent Verifier Predicates

`MonoInstanceSetBuilder` runs a single bounded fixpoint. The verifier checks
the originating MIR, unique in-context instance identities, and closure of
root and instance call targets using a transient membership table. Checks
over the reachable bodies enforce these properties:

1. no residual carrier references any of the callee's generic parameter keys;
2. every carrier type is an admitted scalar (`i32`, `i64`, `bool`),
   independently re-checking the checker's carrier gate;
3. ownership triviality: no Reference or RawPointer carrier, zero
   BorrowCreation / UnsafeScopeBoundary / Deinitialize statements, and every
   call edge carries `MirCallEffect::noActivation()`;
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

## Representable-But-Not-Source-Emitted Guards

Two capability kinds are encoded and component-tested but have no source-level
producer in the stage-3 slice:

- `IrFailureKind::RecursiveInstantiation` (ZOM6010): a chain whose head
  definition repeats with a strictly growing nested substitution. Generic
  bodies cannot call generic callees yet (the checker keeps that ZOM4099
  drain), so only a hand-built fixpoint provider reaches the guard.
- `IrFailureKind::InstantiationBudgetExceeded` (ZOM6011): the fixed instance
  count (`kMonomorphizationInstanceBudget`) or substituted-node count
  (`kMonomorphizationSubstitutionNodeBudget`) is exceeded. With two admitted
  scalar carriers and no generic-to-generic edges the limits are unreachable
  from source; the guard bounds compilation resource use for later slices.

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
digest is SHA-256 over the length-framed substitution record followed, from
the first non-empty witness record onward, by the length-framed witness
record. Ordinary function symbols and the reserved `zom.module_init` entry use separate names. Same-owner co-instances
have distinct digests. The native lowerer resolves each call to the proper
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
case (exit 42) and an object-emission case. i64 joins the admitted scalar set
{i32, i64, bool}; the LIR and LLVM rails already derive 64-bit width from the
semantic carrier. The runtime entry shim still passes only the low 32 bits as
the process exit code, so the fixture returns 42. The inferred literal form
(`identity(42)` under an i64 entry) and an owner-local i64 argument remain
outside this slice because source admission constrains type inference and argument forms.

`tests/integration/core-library/generic-multi-instance-consumer/` is the
joined multi-root fixture: two parameter-free roots each call an identity
instance at a distinct scalar type (`identity(42)` and `identity<i64>(42)`).
It is registered as a run case (exit 42), an object-emission case, and a
deterministic-object case; the object carries `zom.module_init`,
another source symbol, and two distinct `zom.mono` symbols, one per instance.
Both roots return 42 so the run case is independent of which root the
deterministic MIR ordering folds to the entry. The unit test
`MonoSession.twoDistinctInstancesJoinOneModuleWithPositionalEdges` additionally
asserts each call edge targets its instance's positional index, and
`MonoSession.twoRootsShareOneEmittedInstanceBody` asserts two roots sharing one
`InstanceId` emit the instance body once and both edges target that one index.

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
