# RFC 0066 step-6 blocker B1: inherent `this.field` inside a Move-receiver method

Status: landed, 2026-11-21. B2 and both B1 phases (non-generic Move and
generic parametric-Self `this.field`) are implemented with directed probes
green. This record keeps the wall analysis and the phase-2 resolution.

## Required end state

The core `task.zom` join body is:

```
struct Task<T> {
    handle: i64,
    fn join(#[zom::param::move] this) -> T {
        return __zom_task_join(this.handle);
    }
}
```

`this.handle` is a field read through a by-value Move receiver on a generic
nominal, passed as a direct-call argument. Today it fails at the body checker
with `ZOM4125 (MethodCallSemanticsUnavailable)`, zero internal incidents, no
HIR or MIR. Three red probes pin the fact in
`tests/unittests/compiler/mir/built-mir-test.cc` (commit `056e2732`):

1. non-generic Move receiver (`struct Task`),
2. generic Shared receiver (`struct Box<T>`, `fn get(this)`),
3. generic Move receiver (the exact task.zom join shape).

## What already works

- Non-generic Shared receiver: `inherent_method_receiver_field_read_pos_01`
  compiles and runs.
- Trait-impl field read (also non-generic Shared): native fixture
  `impl-receiver-field-consumer`, opened by commit `0a7c99bd`.
- The G2 caller admission (`concreteMoveSelfMethodCallShape`) already emits a
  Move call fact for a Move call on a ground generic nominal; that is why B2
  had facts to consume.
- `nominalFieldShape` already supports generic instantiation: it substitutes
  the nominal arguments into the declared field type
  (`body-checker.cc:1877-1892`). The arity gate it depends on is the blocker.

## The walls, in order

### W1 (body checker) the receiver resolver only builds a closed, borrowed self

`enclosingMethodReceiver` (`compiler/checker/body/body-checker.cc:2425`):

- mode gate accepted only Shared/Mutable. Move is now also accepted and, for a
  Move receiver, `receiverReferenceType` is set to the owner nominal itself
  rather than a `ReferenceTypeData` wrapper (partial edit, behavior-neutral so
  far because later walls still reject).
- The inherent owner type is canonicalized with an empty argument list
  (`body-checker.cc:2507`, `NominalTypeData{scope.owner, {}}`). For a generic
  nominal this mismatches the nominal's declared parameter count.
- `thisReceiverFieldShape` then calls `nominalFieldShape` with that empty
  nominal, whose `nominalTypeSubstitutions` rejects the arity mismatch
  (`compiler/checker/facts/nominal-substitution.cc:26`:
  `genericParameters.size() != subject.arguments.size()`), so the field read
  returns none and the site drains as ZOM4125.

The correct instantiated owner type for a generic method body is the ground
`Self` with the type arguments in scope, not the empty-args closed nominal.
Sourcing it needs the method body's type-variable binding (the per-instance
substitution), which the resolver does not currently receive.

### W2 (body checker) the non-generic Move caller rail excludes Move

`concreteMethodCallShape` routes only a *generic* nominal into the G2 Move
shape (`body-checker.cc:6506`); the zero-generic rail returns none for a Move
receiver (`:6569`). So probe 1's ZOM4125 is the caller rail, independent of W1.

### W3 (HIR builder) the method-body admission and receiver parameter

- `methodReceiverIsBorrowed` (`hir-builder.cc:634`) returns false for Move, so
  the whole-method admission at `:678` rejects a Move method body as ZOM4099.
- `buildMethodReceiverParameter` (`:407`) accepts only Shared/Mutable and always
  builds a `ReferenceTypeData` HirParameter; a Move receiver needs the by-value
  nominal type.
- The receiver-field materialization (`:9732-9740`) asserts the receiver type
  is a `ReferenceTypeData` whose referent equals the field's receiver type; a
  Move receiver is a nominal and must take the same branch shape the by-value
  parameter field already uses (no dereference).
- `nominalSelfType` (`:1835`) also builds an empty-args nominal, the HIR mirror
  of the generic arity wall.

### W4 (MIR) dereference projection assumes a borrowed receiver

`buildReceiverFieldReturn` (`mir-builder.cc:1165`) always emits
`[Dereference, Field]` because Shared `this` is a reference. A by-value Move
receiver needs the `[Field]`-only projection that
`buildByValueParameterFieldReturn` (`:1211`) already uses for an ordinary
by-value parameter. The receiver-field strategy
(`mir-builder.cc:5879`) and the HIR verifier arm (`hir-module.cc:7041`) must
move in lockstep.

## Decision and minimum sequencing

W1's generic instantiation requires threading the method body's ground type
arguments into the resolver and building a parametric nominal, a deeper type
system change than B2's reuse of an existing carrier. It should not be rushed
behind a probe flip. The minimum, behavior-safe order is:

1. Land W2 + the non-generic Move half of W1/W3/W4 first, driven by probe 1.
   No new type machinery: the owner is a closed nominal and the by-value
   projection already exists for ordinary parameters. This proves the Move
   receiver plumbing end to end without generics.
2. Then open the generic owner (the remainder of W1, W3 `nominalSelfType`, and
   the verifier), driven by probes 2 and 3. This is the parametric-Self piece
   and deserves its own red-first slice.
3. Re-evaluate the task.zom body only after both halves are green; R2 remains
   gated on it.

### Phase 1 implementation (landed 2026-11-21, non-generic Move)

The non-generic Move half is implemented and the phase-1 probe compiles end to
end (`checked()`, one HIR and one MIR module, zero incidents). The borrowed
rails are unchanged; every Move branch is a separate path.

- `compiler/checker/body/body-checker.cc`
  - `enclosingMethodReceiver`: accept Move mode; for a Move receiver set
    `receiverReferenceType` to the owner nominal itself and assert
    `NominalTypeData` instead of `ReferenceTypeData`.
  - `concreteMethodCallShape` zero-generic rail: admit Move (it no longer
    returns none for Move), and build the receiver parameter as the by-value
    nominal type rather than a reference.
- `compiler/hir/build/hir-builder.cc`
  - new `methodReceiverIsMove` predicate added to the method-body admission
    alongside `methodReceiverIsBorrowed`.
  - `buildMethodReceiverParameter`: a Move receiver parameter is the self
    nominal directly.
  - receiver-field materialization: accept a nominal receiver parameter (the
    by-value case) with no referent dereference, keeping the reference check in
    an else for Shared/Mutable.
- `compiler/hir/hir-module.cc`
  - method signature mode gate accepts Move; receiver-field verifier accepts a
    nominal receiver whose type equals the projection receiver type, keeping
    the referent check for the borrowed case.
- `compiler/mir/build/mir-builder.cc`
  - `buildReceiverFieldReturn`: omit the leading `Dereference` projection when
    the receiver is a by-value nominal, emitting a single `Field` projection
    like `buildByValueParameterFieldReturn`.

The generic arity wall (`nominal-substitution.cc:26`) is untouched, so probes 2
and 3 still fail at the body checker with ZOM4125; the phase-1 change has no
generic behavior surface.

## Open questions for the generic phase

- Resolved 2026-11-21: a method body is checked against the **open**
  parametric self (`Task<T>` with one `TypeParameter` argument per declared
  generic parameter), not a ground type. The receiver carries that open self,
  and ground monomorphization happens at the call boundary (the G2 rail). No
  per-instance ground binding is threaded into the body.
- Does the monomorphization gate (`validateInstanceBody`, `NonScalarCarrier`)
  accept the resulting all-scalar `Task<i64>::join` slot, per RFC 0066 R6?

## Phase 2 landed (2026-11-21, generic parametric Self)

The generic Move-receiver `this.field` body now compiles end to end. A
method body reasons over open type variables, so every layer that builds the
method self type must construct the parametric nominal
`Owner<TypeParameter...>` rather than the empty-args closed nominal.

Two independent walls were removed, each with a closed-nominal degeneration
that keeps every non-generic path identical:

1. Empty-args self type, in both producers.
   - Checker `enclosingMethodReceiver` now builds the receiver owner through a
     `parametricSelfType` helper (`body-checker.cc`), and
     `thisReceiverFieldShape` resolves the field against the receiver's
     instantiated self type instead of `closedNominalData(owner)`, so the
     `nominalTypeSubstitutions` arity gate sees matching parameter/argument
     counts for a generic owner.
   - HIR `nominalSelfType` was replaced by a parametric `parametricSelfType`
     (`hir-builder.cc`) fed from the local signature facts; all five method
     self-type call sites (three receiver-parameter builders and the two
     `methodSelfType` arms) use it. The empty-args helper had no remaining
     caller and was deleted.
2. Identity substitution infinite recursion. The open self's argument at each
   position is that same declared type parameter, so `nominalTypeSubstitutions`
   emits an identity binding `T -> T`; `SubstitutionWalker::walk` expands a
   mapped type parameter into its argument and recursed into itself until the
   stack overflowed. `nominalFieldShape` now drops identity bindings before
   calling `substituteType`: an identity binding changes nothing, so the open
   declared field type stands. A ground instantiation never has a
   type-parameter argument, so no ground binding is removed and the G2 rail is
   unchanged.

The phase-1 HIR verifier and MIR projection arms already distinguish a
by-value nominal receiver from a borrowed reference receiver, so they accept
the parametric nominal without further change; canonical interning makes the
open self type id identical across the checker and HIR layers.

The probe was corrected while flipping red to green. A body declared
`-> T` cannot return `this.handle` when `handle: i64`, because open checking
reports a genuine `ZOM4009` type mismatch (`i64` is not `T`); that is correct
language behavior, not a capability wall. The type-correct probe gives the
field the same type as the result (`value: T`, `-> T`), mirroring the
`Box<T>` Shared probe with the receiver switched to Move. The real `task.zom`
join returns `T` through `__zom_task_join`, so it does not hit this shape.

Current probe state in `built-mir-test.cc`:

- non-generic Move `this.field`: green (phase 1),
- generic Shared `Box<T>::get`: still drains ZOM4125 at the call site (the
  optional Shared-generic wall, intentionally untouched),
- generic Move `Task<T>::join` over a `T` field: green end to end, zero
  diagnostics, zero incidents, one HIR and one MIR module.

The generic Shared caller drain remains out of scope unless a fixture needs
it; the task.zom path requires only the Move rail.
