---
rfc: 69
title: All-Shape Non-Unwind Drop Glue And Runtime Drop ABI
type: runtime
status: ACCEPTED
author: ZOM Compiler Team
review-manager: rfc
required-owners: [binder-checker, concurrency, error-system, ir-backend, runtime-memory, spec-audit, verification]
approvers: [binder-checker, concurrency, error-system, ir-backend, runtime-memory, spec-audit, verification]
created: 2026-12-23
updated: 2026-12-24
area: runtime
requires: [6, 7, 21, 43, 46, 52, 63, 64, 68]
supersedes: []
superseded-by: []
discussion: docs/rfc/tracking/0069-all-shape-non-unwind-drop-glue-and-runtime-abi-review.md#discussion-record
decision: docs/rfc/tracking/0069-all-shape-non-unwind-drop-glue-and-runtime-abi-review.md#decision-record
implementation: docs/rfc/tracking/0069-all-shape-non-unwind-drop-glue-and-runtime-abi-review.md#implementation-tracker
tracking-issue: docs/rfc/tracking/0069-all-shape-non-unwind-drop-glue-and-runtime-abi-review.md#review-tracker
---

# RFC 0069: All-Shape Non-Unwind Drop Glue And Runtime Drop ABI

## Summary

This RFC freezes the normal-path, non-unwind drop glue contract for every ZOM
value shape and the runtime drop ABI that supports it. It records the baseline
already implemented for primitives, references, raw pointers, function
pointers, nominal `struct`/`class`/`enum` values, tuples (including closure
capture tuples), and fixed arrays, and it closes the three remaining shape
gaps as a phased implementation:

- G4.1 closes structural `ObjectTypeData` cleanup with deterministic reverse
  field traversal and closes `UnionTypeData` and error-union tagged payload
  cleanup through canonical alternative positional projections and per-tag LIR
  guards, while requiring a module-unique error-union success role and failing
  closed when that role is missing or ambiguous.
- G4.2 closes dynamic dispatch for owned `dyn` values by fixing the vtable
  prefix and drop-glue slot layout, the drop thunk signature, and the
  `LogicalDropDynamicAction` producer and lowering contract from the ownership
  overlay through verified MIR, `zomc-native`, LIR, and LLVM.
- G4.3 removes the dead runtime symbol `__zom_drop` from the closed LIR
  runtime symbol set and the runtime archive once G4.1 and G4.2 have landed,
  leaving static structured drop glue and vtable drop thunks as the complete
  normal-path cleanup mechanism.

Slices, dynamic arrays, generic instantiation, unwind landing pads, and
source-level `new`/`delete` lowering are explicitly outside this RFC. The
proposal is ACCEPTED with all seven required owners approved; discussion and
implementation tracking are recorded in the linked review tracker, including
the Decision Record (`#decision-record`).

## Motivation

ZOM specifies deterministic ownership-based cleanup on every normal exit
([Chapter 14](../spec/chapters/14-memory-management.md)). The compiler has
three connected mechanisms: the marker proof engine in
`compiler/checker/body/marker-proof.cc`, the logical drop plan in
`compiler/ownership/overlay/overlay-drop-plan.cc` and the ownership event
overlay, and native drop lowering in `compiler/lir/lir-drop-lowerer.cc` plus
`compiler/lir/lir-module-lowerer.cc`. The recorded review baseline at commit
`8b9b167c` is implemented, not a plan: it includes deterministic cleanup for
primitives, references, raw pointers, function pointers, nominal structs,
enums, and classes, tuples including closure capture tuples, and fixed
arrays; it also includes PR #102 (`413c08e0` implementation and `a57ffd7c`
test alignment), which implements structural object and union marker and
cleanup closure, positional projections, overlay and built-MIR validation,
qualified optional-object HIR rejection, tag-guarded union lowering, the
reverse canonical object-field cleanup order, and the associated tests. This
RFC preserves that implemented baseline contract and closes the remaining
dynamic-dispatch and runtime-ABI work.

**Historical gap before `413c08e0`.** The following defects are recorded
against the actual earlier commit `45ec8bfe` (the parent of `413c08e0`), not
against the implemented baseline `8b9b167c` and not against the target design
defined by this RFC:

- At `45ec8bfe`, the cleanup discovery path did not close object fields:
  `hasDropComponent` traversed only `TupleTypeData`, `FixedArrayTypeData`, and
  `NominalTypeData`; `storedFieldProjections` in `overlay-drop-plan.cc` had no
  object branch; and `HirBuildContext::scopedDropTypes` in
  `compiler/hir/build/recursive-hir-destructors.cc` traversed the same three
  shapes only. `MarkerProofEngine::ownedStructure` is nominal-only by design
  (`OwnedStructure::Field` carries a `DefId` and a `SemanticTypeId`, while
  `ObjectTypeData` fields are positional and have no `DefId`), so object
  closure must not be routed through `ownedStructure`. Because no object
  child components were discovered and `foldProjectionTree` only attached a
  `LogicalDropBuiltinAction` in its `Linear+`/non-`Copy` case when
  `childComponents` was non-empty, an object carrying cleanup components folded
  to an action-free component with `nativeDrop` false. `nativeDropActions`
  emitted no `NativeDropAction`, `expandBuiltin` was never called for that
  object, and object fields with declared `deinit` or nested cleanup
  obligations were skipped without a diagnostic. Optional object fields had no
  verified native carrier and needed an explicit HIR rejection so they could
  not reach drop lowering with unverified storage. Commit `413c08e0`
  implements these object and union closure paths at the recorded baseline;
  this RFC retains the qualified optional-object boundary.
- At `45ec8bfe`, `UnionTypeData` had a canonical tagged carrier only through
  the error-union role machinery in `compiler/lir/lir-error-lowering.cc`: tag
  zero was the success component and tags `1..n` were residuals in canonical
  key order. A union value type could carry multiple `(valueType, successType)`
  roles in one module; `FunctionLowerer::resolveLocalCarriers` resolved the
  role of each local into `localSuccesses`, while `ModuleLowerer::carrierFor`
  only resolved a unique module-wide role. `marker-proof.cc` had no union
  structural branch, and `hasDropComponent`, `storedFieldProjections`,
  `validDropField`, and `scopedDropTypes` had no union branch. The
  `expandBuiltin` final `else if` did not accept an unhandled root as a leaf:
  it returned `false` for any remaining root type
  (`id == drop.place.resultType()`) and for any remaining nested type whose
  tag was not `Primitive`, `Reference`, `RawPointer`, or `Function`; only
  non-root leaf types fell through. The silent defect was earlier, in
  discovery and projection: union alternatives received no positional field
  projections, so `expandBuiltin` had no union branch and active tagged
  payloads were not cleaned up; a hand-built builtin union drop reached the
  fail-closed final check, and an untagged union was not rejected with an
  explicit diagnostic. This must be distinguished from signature rejection: at
  `45ec8bfe`, `compiler/hir/build/collect-callable-header.cc:88-93` already
  explicitly rejected a bare `UnionTypeData` success type (lines 88-89) and
  every bare union parameter (lines 90-93) through `unsupported()` before HIR
  construction, so the historical gap was never "unions were accepted in
  signatures." The actual missing slice was the union drop/cleanup machinery
  (marker structural branch, discovery/projection, tag-guarded lowering),
  which PR #102 (`413c08e0` implementation and `a57ffd7c` test alignment)
  supplied at the recorded baseline. Commit `413c08e0` implements the union
  closure at the recorded baseline.
- The recorded implemented baseline `8b9b167c` still declares
  `LogicalDropDynamicAction` in
  `compiler/ownership/overlay/ownership-event-overlay.h`, accepts it in
  `validDropAction`, and compares it in
  `compiler/ownership/facts/resources.cc`, but `overlay-drop-plan.cc` does not
  yet produce it. `nativeDropActions` in `tools/zomc/zomc-native.cc` returns
  failure for any action that is not declared or builtin,
  `lir::NativeDropTarget` has no dynamic alternative, and `lir::Vtable` stores
  only method indices and ancestor vtable ordinals. Chapter 3 defines a
  two-word `dyn` carrier and a final `drop_in_place(*mut ())` slot with three
  prefix words, but the current LIR and LLVM vtable emission do not
  materialize that layout; G4.2 closes this remaining baseline work.
- The recorded implemented baseline `8b9b167c` still defines
  `runtime/drop.c` with `__zom_drop(void*)` as an empty no-op. No production
  compiler lowering emits a call to it: declared destructors lower to module
  callables and builtin drops expand structurally. It remains one of the ten
  symbols in the closed LIR runtime domain in
  `compiler/lir/verify/lir-verifier.cc`, is linked into the runtime archive by
  `runtime/CMakeLists.txt`, is required by the coverage validator
  `scripts/check-coverage-lcov.py`, and is called directly only by runtime
  tests. G4.3 removes this dead no-op symbol so the runtime drop contract is
  unambiguous.

The Phase G4 task in `docs/design/remaining-work-task-list.md` is "drop glue
codegen for all shapes; runtime `__zom_*` ABI completion". G2 Linear guards
(RFC 0063) and async frame destruction (RFC 0064) depend on complete normal
path cleanup. G3 landing pads (RFC 0046) must later reuse the same cleanup
semantics on unwind edges rather than define a second one. This RFC fixes the
normal-path contract before those consumers and the implementation slices
depend on it.

## Goals

- Define the canonical normal-path drop contract for all fourteen value shapes
  in ZOM and state the deterministic traversal, guard, and ordering rules.
- Close G4.1 for `ObjectTypeData` with reverse canonical `ObjectTypeData.fields`
  traversal shared by `hasDropComponent`, drop-plan field projection, overlay
  validation, HIR destructor-scope discovery, and LIR expansion, without
  changing the nominal-only `MarkerProofEngine::ownedStructure` shape.
- Close G4.1 for `UnionTypeData` and error unions with tagged active-payload
  cleanup through canonical alternative positional projections and per-tag LIR
  guards, module-unique error-union role resolution with explicit fail-closed
  handling for missing or multi-role layouts, and optional-object HIR rejection
  with ZOM4099 within the qualified `containsOptionalObjectSemanticType`
  boundary, with nominal-nested optional objects rejected later by the carrier
  and drop overlay.
- Close G4.2 for owned `dyn` / `ExistentialTypeData` values: define the vtable
  prefix words, method and ancestor slot ordering, final drop-glue slot, drop
  thunk signature and body contract, and the producer and consumer chain for
  `LogicalDropDynamicAction` from ownership overlay through verified MIR,
  `zomc-native`, LIR, and LLVM.
- State explicitly that `&dyn`, `&mut dyn`, raw pointers to `dyn`, slices, and
  function pointers are non-owning and never drop their referents or pointees.
- Propose the disposition of `runtime/drop.c` (`__zom_drop`): remove the dead
  symbol at G4.3 closure, keep the four hosted `__zom_heap_*` entries in
  `runtime/alloc.{h,c}` unchanged, and keep `ExecutableImageInspector` free of
  a hardcoded drop symbol.
- Specify the interfaces to G2 (RFC 0063 Linear guards and RFC 0064 async
  frame drop) and G3 (unwind landing pads and RFC 0046).
- Specify the CI verification plan, including the macOS debug unit-test
  matrix versus the Linux LLVM backend job, a line-level coverage requirement
  measured against the frozen diff base in
  `tests/coverage/implementation-series-base.txt` with LCOV executable lines as
  the denominator, and direct runtime C ABI testing.

## Non-Goals

- Unwind cleanup, landing pads, `catch_unwind`, or panic recovery. Those
  belong to G3 and RFC 0046; this RFC defines normal-path cleanup only.
- Source-level `new` or `delete` lowering, heap ownership semantics, or
  deallocation inside drop glue. RFC 0068 explicitly leaves those out, and
  source allocation/deallocation requires a separate complete language RFC.
- Dropping elements through a `SliceTypeData` value. A slice is a non-owning
  view.
- Implementing `DynamicArrayTypeData` drop glue. Dynamic array codegen is
  blocked on remaining F3 work and stays fail-closed.
- Generic type or function instantiation, type-parameter carriers, or open
  generic `dyn` types. Those are blocked on E1 and remain fail-closed.
- Changing `runtime/alloc.{h,c}`, the four `__zom_heap_*` entries, the RFC
  0063/0064 freestanding `__zom_alloc`/`__zom_free` reservations, or the
  executable inspector's required-symbol model.
- Adding a new runtime C symbol for drop glue, a compatibility alias for
  `__zom_drop`, or a second drop mechanism alongside structured glue and
  vtable thunks.
- Adding source syntax, parser grammar, AST nodes, or user-visible diagnostic
  codes. This is a compiler and runtime contract over verified shapes.

## Prior Art

- **Rust `Drop` and MIR drop elaboration.** Rust generates compiler-owned drop
  glue for every type, runs `drop_in_place` for values with a drop obligation,
  stores a drop shim in trait-object vtables, and drops enum payloads only for
  the active discriminant. ZOM copies the compiler-generated glue model, the
  active-variant guard, and a vtable drop slot for existential values. ZOM
  differs by having no `Drop` trait implementation surface: a declaration may
  supply one `deinit` body (Chapter 14), aggregate cleanup is structural, and
  panics abort rather than unwind under the current RFC 0046 contract. Rust's
  unwind drop glue is therefore outside this RFC.
- **Swift `deinit` and value witness tables.** Swift value witness table
  entries such as `destroy` and `destroyArray`, together with `deinit`, provide
  per-type destruction including existential containers. ZOM copies the
  per-type destruction operation and declaration-level `deinit`. ZOM avoids
  hidden reference counting, weak references, and implicit shared ownership;
  Chapter 14 defines affine ownership with non-owning borrows, so a `dyn`
  carrier is not an ARC box and a `&dyn` borrow never retains or destroys the
  referent.
- **C++ destructors and the Itanium C++ ABI.** Mature C++ compilers lower
  destructors with deterministic reverse member order, virtual destructor
  slots in vtables, and separate complete/deleting variants. ZOM copies the
  reverse declaration order, active-discriminant cleanup, and vtable-based
  virtual dispatch of destruction. ZOM avoids exception unwinding in the
  normal path, avoids a deleting destructor or implicit deallocator because
  source `new`/`delete` is out of scope, and does not allow `deinit` to be
  overridden or called directly (Chapter 14).
- **Zig explicit cleanup.** Zig has explicit `defer`/`errdefer` and explicit
  `deinit` functions without compiler-inferred drop obligations. ZOM keeps
  explicit `deinit` bodies but automates invocation through verified ownership
  and drop elaboration; Zig validates that structured cleanup, array element
  order, and active-tag handling are explicit in generated code, while ZOM
  must additionally prove marker-derived obligations agree with lowering.

Common defects in these designs are double drops, dropping inactive enum or
union payloads, dropping through non-owning references, missing cleanup for
zero-sized or nested components, unmatched drop flags across partial moves,
and treating a no-op runtime entry as type-directed glue. The design below
addresses each defect with explicit shape handling, guards, deterministic
order, and fail-closed checks.

## Guide-Level Explanation

ZOM cleanup is ownership-based and deterministic on every normal exit. A value
whose type is not `Copy`, or that carries a `Linear` obligation, is dropped at
the end of its owning scope, when overwritten, when replaced, or when a normal
return transfers the obligation. Moving a value transfers the obligation; it
does not run cleanup at the source.

A declared `deinit` body is the maximal cleanup action for a type only when it
is the verified authoritative cleanup recipe covering the whole aggregate
storage and recipe (the authoritative whole-aggregate coverage proof stated in
the drop-plan contract below). When a nominal or class value declares such an
authoritative `deinit`, the compiler calls it once and does not also drop its
fields; an unproved `deinit` suppresses no descendant cleanup obligation.
Otherwise a nominal struct's cleanup follows its stored fields in reverse
declaration order:

```zom
struct Parcel { mut value: i32, deinit() { this.value = 0; } }
struct Owner { first: Parcel, second: Parcel }
```

An `Owner` value drops `second`, then `first`, because no `Owner` `deinit`
exists. If `Owner` declares an authoritative `deinit` covering the whole
aggregate storage and recipe, only that body runs and suppresses field cleanup;
without that proof every field obligation is retained. The current Chapter
14 text states the general aggregate rule as reverse initialization order and
an initialized prefix; this RFC amends that clause for structural objects
(see Deterministic order and partial initialization below). An enum or
error union drops only the payload of the active variant or tag; inactive
payloads are never touched. A structural object's fields are initialized in
source/literal order, but cleanup walks the stored canonical
`ObjectTypeData.fields` vector in reverse (the vector is sorted by the
encoded canonical field-name key, not source declaration order). Partial
object initialization never assumes the initialized fields form a prefix or
suffix of either order: cleanup walks the reverse canonical vector and drops
only fields whose per-field drop flag or initialization fact is set, skipping
uninitialized fields. A tuple,
including a closure capture tuple, drops its elements in reverse element order,
and a fixed array drops its elements in reverse index order up to the current
64-element limit; a zero-sized element that carries a drop obligation is still
dropped with its per-element aligned sentinel receiver.

A `dyn I` value is an owned first-class value stored as two words, a data
pointer and a vtable pointer. Its vtable ends with a drop-glue pointer for the
erased concrete type. Dropping an owned `dyn I` value calls that slot with the
data pointer. By contrast, `&dyn I` and `&mut dyn I` are non-owning borrows and
never drop the referent; raw pointers to `dyn` are non-owning unsafe addresses
and are also never dropped.

A slice `[T]` is a borrowed view and never drops its elements. A dynamic array
`T[]` is owned, but its codegen remains fail-closed until F3 lands and is not
part of this RFC. Generic values require E1 instantiation and remain
fail-closed. Unwind landing-pad cleanup is deliberately separate and belongs
to G3 and RFC 0046; the current abort panic path performs no cleanup.

`__zom_drop` is not a user-facing or compiler-facing drop entry. Once G4.1 and
G4.2 land, this RFC removes it so every executable is cleaned up by structured
module-local drop glue or a vtable drop thunk.

## Reference-Level Design

### Normal-Path Cleanup Invariants

The following invariants hold for every drop action produced by G4:

1. Cleanup is triggered only on normal control-flow edges: scope death,
   `StorageDead`, `Deinitialize`, overwrite, drop-and-replace (overwrite with
   an owning destination), and normal return. Unwind edges, panics, traps, and
   unreachable exits perform no G4 cleanup.
2. A drop action is attached to the verified initialization event and is
   discharged according to `LogicalDropPlanComponent` and the drop-discharge
   inventory in `DropElaboratedMir`. Drop-plan modes are `Closed` (the value is
   definitely initialized) and `Open` (a drop flag decides whether the action
   runs). `NativeDropKind::Logical` runs at a lifetime boundary;
   `NativeDropKind::Overwrite` runs before replacing an existing value and
   stages the replacement value before the cleanup.
3. A declared `deinit` is a maximal action: `LogicalDropDeclaredAction` or
   `NativeDeclaredDrop` suppresses descendant components only when that declared `deinit` is the verified authoritative cleanup recipe covering the whole aggregate storage and recipe; otherwise every descendant obligation is retained. A structural
   cleanup action is `LogicalDropBuiltinAction` or `NativeBuiltinDrop` and
   walks stored components in the shape's canonical reverse order: nominal
   fields in reverse declaration order and structural object fields in reverse
   canonical `ObjectTypeData.fields` vector order.
4. An aggregate cleanup runs children before the parent. Components are
   contiguous in cleanup order (`declarationOrdinal` 0 is first), and no
   component may be both an ancestor and a descendant of another component.
   For a partially initialized structural object, the component set is the
   actual initialized field set in reverse canonical
   `ObjectTypeData.fields` order, not an assumed canonical prefix; object field
   initialization follows source declaration order while cleanup follows that
   reverse canonical order.
5. Inactive enum variants and inactive union/error-union payloads are never
   addressed or dropped. Each variant or tag arm is guarded by a `SwitchInt`
   on the i32 tag at physical offset zero for the active representation.
6. Drop flags are cleared before the cleanup call starts and are updated
   through projections using the existing `containsDropPlace` tracking. Drop
   flags never cross a `Dereference` step; overwrite prefix matching uses the
   existing dereference-aware matcher so dropping through `&mut T` chains is
   supported without aliasing a flag through a reference.
7. Non-owning shapes (`&T`, `&mut T`, `*const T`, `*mut T`, function pointers,
   slices, and `&dyn`/`&mut dyn`) never emit a drop action for their referent,
   pointee, or elements. An action-free logical component may still be
   recorded for obligation bookkeeping, but `nativeDrop` is false and no
   runtime cleanup is emitted.
8. Any type shape that has a drop obligation but lacks an admitted lowering
   rule fails closed. The existing `expandBuiltin` final `else if` already
   rejects any remaining root type and rejects any remaining non-root type
   except the four leaf tags (`Primitive`, `Reference`, `RawPointer`,
   `Function`); only non-root leaves fall through. G4 must preserve that
   fail-closed behavior and close the earlier marker proof, drop-plan, and
   HIR discovery gaps so admitted shapes reach `expandBuiltin` with a real
   action.

### Unified Obligation Classification

Every drop-plan component is classified by one closed `ObligationClass`
computed from its Copy and Linear marker decisions. Projection and fold, owned
existential action emission, cast transfer, and resource discharge must all use
this same classifier; no stage may override it with a local `copy` or `action`
predicate.

| Copy decision | Linear decision | `ObligationClass` | `DropRequirement` | Admitted drop action |
|---|---|---|---|---|
| positive | negative | `None` | no static resource fact for the root itself; verified concrete closure or retained descendants may still carry obligations | a static `None` root emits no root-level direct action of its own, while retaining every descendant and error-union active-branch obligation to be discharged by its own component action; an owned existential whose static class is `None` over a verified concrete closure carrying cleanup or `Linear` obligation still receives its required `LogicalDropDynamicAction`; any action not justified by concrete or descendant obligation is rejected |
| negative | negative | `LogicalOnly` | `Logical` | declared, builtin, dynamic, or action-free |
| positive | positive | `LinearOnly` | `Linear` | action-free for non-dynamic structural roots (with children retained); `LogicalDropDynamicAction` for an owned existential |
| negative | positive | `LinearAndLogical` | `LinearLogical` | declared, builtin, dynamic, or action-free |

- **Projection and complete aggregate fold.** `foldProjectionTree` selects its
  branch from the root node's `ObligationClass` only to describe that root
  node's own direct obligation; the root classification never suppresses,
  discards, or replaces descendant components. For a root whose class is
  `None` (`Copy+ && Linear-`), the root itself emits no root-level direct action
  or root component, and the fold still runs the complete postorder child fold
  and retains every child component carrying a cleanup, `Linear`, or
  Linear-resource obligation, including every error-union active-branch
  obligation; a `None` root may not drop a descendant or active-branch
  obligation. A direct declared `deinit` remains a single maximal component
  that suppresses its descendants only when that outer `deinit` is the verified
  authoritative cleanup recipe covering the whole aggregate storage and recipe;
  no root class, action, or fold shortcut may suppress a child obligation
  without that explicit coverage proof.
  `LinearOnly` (`Copy+ && Linear+`) requires every immediate child of a
  non-existential structural root to be `Copy+` (the structural Copy proof
  already enforces this; such Copy+ children may still carry `Linear`
  obligations) and emits an action-free root component even though the root is
  Copy-positive, while retaining every child component carrying cleanup or
  Linear obligations; it never emits a root-only result that discards children
  or any aggregate/error-union active-branch obligation. An owned existential
  in `LinearOnly` takes the dynamic action path below. For `LogicalOnly` and
  `LinearAndLogical`, and for every aggregate whose root is not proven to own
  the descendants' cleanup recipe, the fold must first fold every child in
  canonical reverse cleanup order and retain every child component; it must
  never replace a non-empty child fold with a root-only component. The same
  retention rule applies to every nested child component, including the active
  payload branches of a union or error union: a child with a declared `deinit`,
  a builtin cleanup, a nested dynamic action, or a Linear resource obligation
  remains in the complete list unless an outer declared `deinit` is proven to
  cover that child's storage and recipe. An error union's active branch
  obligation is folded independently and remains present regardless of the root
  union's class; a `None` or `LinearOnly` union root never discards it. Without
  such an outer coverage proof no aggregate root may suppress, merge away, or
  double-count a child obligation. A root `LogicalDropBuiltinAction` is emitted
  only when no retained child component carries a drop action; when child
  components carry actions (including nested `LogicalDropDynamicAction`
  components), the children are the sole cleanup actions and a root component,
  if needed for a Linear obligation, is action-free. If a parent builtin
  expansion would overlap a child component's action, lowering fails closed
  rather than expanding the parent and dropping the child twice. A declared
  `deinit` on a `Copy+` type remains rejected, and no declared or builtin
  action is admitted in `LinearOnly`.
- **Owned existential dynamic action and exactly-one nested discharge.** An
  owned `ExistentialTypeData` receives one `LogicalDropDynamicAction` whenever
  its static class is not `None` or its verified erased concrete obligation
  closure carries any cleanup action or `Linear` obligation. The only owned
  existential with no dynamic action is one whose static class is
  `Copy+ && Linear-` and whose erased concrete closure is recursively
  drop-trivial with zero `Linear`/resource obligations. Both `Copy-` classes
  and `LinearOnly` (`Copy+ && Linear+`) always receive the action; a static
  `Copy+ && Linear-` interface view over a concrete type with a cleanup or
  `Linear` obligation retains the action and discharges that obligation
  through the concrete vtable recipe, so no undischarged `Linear` obligation is
  lost through a weaker interface view. The static cleanup action is determined
  by the destination static class and concrete closure, not by the concrete
  value's cleanup alone: for a concrete type with no cleanup and no `Linear`
  obligation, a same-principal Copy weakening from `dyn Drawable + Copy`
  (static class `None`, no action) to `dyn Drawable` (static class
  `LogicalOnly`) keeps the concrete obligation trivial and reuses the same
  vtable and that concrete type's own callable non-null no-op drop thunk slot
  unchanged, while the destination static view must emit
  `LogicalDropDynamicAction` and dispatch through that reused callable non-null
  no-op drop thunk slot. Each drop-trivial concrete type identity has its own
  independent callable non-null internal no-op drop thunk; reuse of a no-op
  drop thunk is allowed only across multiple interface vtables or
  same-principal weakening views of that same concrete type identity, and
  sharing or reusing any drop thunk (including a no-op thunk) across different
  concrete type identities is rejected by the LIR module verifier. The action is
  the maximal logical
  component for that owned existential instance itself: it replaces only
  duplicate per-field logical components of that same existential place and
  never suppresses a sibling or enclosing aggregate component, and the
  concrete recipe it binds retains every concrete child action. Every nested
  owned existential action appears exactly
  once in the complete folded list, maps through `nativeDropActions` to exactly
  one `NativeDynamicDrop`/`NativeDropAction`, and reaches exactly one native
  dynamic drop call in LIR/LLVM; the drop-discharge inventory verifies one
  native discharge per dynamic ownership generation, and no enclosing parent
  builtin action may also drop that nested place.
- **Cast-specific obligation preservation.** `DynErase`, `DynUpcast`, and
  type-changing cast resource plans record the source and destination
  `ObligationClass` plus the underlying obligation generation and explicit
  cast-specific preservation proof; class equality alone is insufficient.
  Concrete marker decisions and static existential marker decisions are
  distinct and must not be conflated:
  - **Concrete marker decisions.** For a concrete type `T`, the checker proves
    `Copy`, `Linear`, `Send`, and `Sync` on `T` itself; these three-state
    decisions are what the vtable `marker_bitmap` records and what the
    concrete cleanup obligation derives from.
  - **Static existential marker decisions.** For `dyn I`, the static marker
    decisions are determined solely by the target interface constraints
    through `requiredExistentialMarkers` in `marker-proof.cc:460-481`: the
    marker-only interfaces collected from `existential.markers`, the principal
    and additional interfaces, and their transitive parents (the
    `ExistentialTypeData` branch at `marker-proof.cc:596-600` returns positive
    only when that required set contains the queried marker). A concrete
    type's positive marker does not by itself make `dyn I` statically
    positive, and an interface-required marker is never assumed without a
    positive proof on the erased concrete type.

  The legal static-view transfers are closed and explicit; anything outside
  this table is an unauthorized cast and fails closed:

  | Route | Static marker transfer | Underlying concrete obligation | Admitted only when |
  |---|---|---|---|
  | `DynErase` `T` to `dyn I` | May legally weaken: the destination static markers are exactly `requiredExistentialMarkers(I)`; no static marker may be enhanced beyond `T`'s proved decisions | Retained unchanged: concrete marker decisions, `marker_bitmap`, cleanup recipe, `Linear` obligation, generation | Every marker in `requiredExistentialMarkers(I)` is proved positive on concrete `T`; the concrete cleanup and `Linear` obligation remain carried by the `Drop` thunk, dynamic action, and `marker_bitmap` |
  | `DynUpcast` `dyn I` to `dyn J` (strict ancestor or same-principal static weakening) | May legally weaken or stay equal: destination static markers are `requiredExistentialMarkers(J)`, a subset of `requiredExistentialMarkers(I)` for a strict ancestor because the interface-bound walk includes ancestors, or a subset for the same principal when source marker constraints are removed; never enhance | Retained unchanged: payload slot, generation, concrete recipe, concrete bitmap, and the concrete type's own callable non-null drop thunk slot (a callable non-null no-op drop thunk for a drop-trivial concrete type or a concrete drop thunk; never another concrete type's thunk, null, or sentinel; a no-op drop thunk is never shared or reused across different concrete type identities); strict ancestor uses a same-origin `VtableSlotLoad(Ancestor)`, while same-principal static weakening reuses the original source vtable pointer unchanged. The static-view-driven logical drop action is determined by the destination static class and concrete closure and may change under legal weakening: a no-cleanup, no-`Linear` concrete value in same-principal Copy weakening `dyn Drawable + Copy` (static `None`, no action) to `dyn Drawable` (static `LogicalOnly`) emits `LogicalDropDynamicAction` through the reused callable non-null no-op drop thunk slot | `J` is either a closed strict ancestor instance or the same principal instance with a subset of static markers; no new static marker appears; the destination pair preserves the source `PairOrigin` |
  | `Identity` | Unchanged | Preserved unchanged | Same type and generation |
  | `UnionInject` active alternative `T` to `U` | Union static markers are structural over all alternatives (Copy and Send structural, Linear explicit-only); injection does not change `U`'s marker decisions and never promotes `T`'s markers to the union's static view | Active alternative payload cleanup, dynamic action, and `Linear` obligation retained and guard-selected by the injected tag | `U` is a tagged error-union layout; the active alternative action and any `Linear` obligation are preserved and never dropped |
  | `CheckedPayload` | Payload/checked value marker decisions unchanged; never enhanced | Checked value cleanup and `Linear` obligation preserved unchanged | Proof succeeds and no drop or discharge is duplicated |

  A static weakening (for example a `Copy+` concrete type erased to an
  interface that does not require `Copy`, a concrete type whose closure is
  non-trivial or `Linear+` erased to an interface with weaker static markers,
  or a same-principal `DynUpcast` such as `dyn Drawable + Send` or
  `dyn Drawable + Copy` to `dyn Drawable` at
  `tests/unittests/compiler/lir/dyn-upcast-ir-test.cc:111-147`) is legal only
  while the underlying concrete obligation stays complete: `marker_bitmap`
  still records `T`'s proved concrete decisions, the `Drop` thunk still
  implements `T`'s concrete recipe, and the owned existential dynamic action
  remains mandatory whenever the concrete closure carries a cleanup or `Linear`
  obligation. A same-principal upcast reuses the incoming vtable pointer
  unchanged (`expectVtableReuse` in `dyn-upcast-ir-test.cc:66-81`) and preserves
  the payload slot, generation, concrete recipe, the concrete type's own
  callable non-null drop thunk slot (a callable non-null no-op drop thunk for a
  drop-trivial concrete type; reusable only across multiple interface vtables
  or same-principal weakening views of that same concrete type identity, never
  across different concrete type identities), and concrete bitmap; the drop
  slot is never a null pointer or sentinel index, a null or sentinel drop slot
  is rejected, and sharing or reusing any drop thunk (including a no-op thunk)
  across different concrete type identities is rejected by the LIR module
  verifier. It does not
  preserve a prior static action when legal weakening changes the destination
  static class: a no-cleanup, no-`Linear` concrete value upcast from
  `dyn Drawable + Copy` (static `None`, no action) to `dyn Drawable` (static
  `LogicalOnly`) must emit `LogicalDropDynamicAction` through the reused
  callable non-null no-op drop thunk slot, while the concrete obligation,
  vtable, and drop thunk slot remain unchanged. The binding-only synthetic
  same-principal upcast at `dyn-upcast-ir-test.cc:187-204` confirms this is
  legal with zero module vtables. A strict ancestor upcast loads its target
  vtable through a same-origin `VtableSlotLoad(Ancestor)`, also preserves those
  concrete fields, and likewise derives its static logical action from the
  destination static class and concrete closure. Enhancing a static
  existential marker beyond
  what the concrete type proves, claiming an interface-required marker without
  a positive proof on `T`, or dropping an undischarged `Linear` obligation is
  rejected. Any cast that changes the Copy/Linear decisions beyond this closed
  table, drops a Linear or cleanup obligation without a verified discharge, or
  maps the source action to a thunk that does not implement the same concrete
  recipe is an unauthorized cross-class cast and fails closed.
  `CastResourceRouteDynErase`
    carries the exact selected `InterfaceInstantiation`
  (full closed instance), implementation, witness proof, source concrete
  drop action, and resulting dynamic action; the verifier proves the resulting
  `LogicalDropDynamicAction{existentialType}` is the same underlying concrete
  obligation (same concrete action and ownership generation reified into the
  dynamic carrier), not a new independent action, and that the source becomes
  dead after the cast. `CastResourceRouteDynUpcast` carries the source and
  target closed `InterfaceInstanceId` path and proves the embedded payload,
  obligation generation, concrete recipe, the concrete type's own callable
  non-null drop thunk slot (a callable non-null no-op drop thunk for a
  drop-trivial concrete type; reusable only across multiple interface vtables
  or same-principal weakening views of that same concrete type identity, never
  across different concrete type identities), and concrete bitmap are
  unchanged by the upcast; a strict ancestor upcast
  consumes a same-origin `VtableSlotLoad(Ancestor)` while a same-principal
  static-marker weakening reuses the original source vtable pointer unchanged.
  Neither may enhance a static marker or alter the concrete obligation, recipe,
  drop thunk slot, generation, or bitmap; a null or sentinel drop slot is
  rejected, and sharing or reusing any drop thunk (including a no-op thunk)
  across different concrete type identities is rejected by the LIR module
  verifier. The static-view-driven logical drop action is recomputed from the
  destination static class and concrete closure, so a legal same-principal Copy
  weakening may change the emitted static action (from no action at
  `dyn Drawable + Copy` to `LogicalDropDynamicAction` at `dyn Drawable` through
  the reused callable non-null no-op drop thunk slot) without changing the
  concrete obligation, vtable, or callable non-null drop thunk slot.
  `Identity`, `UnionInject`, and `CheckedPayload` routes likewise preserve
  their specific underlying obligation: identity keeps the same generation and
  action; union injection preserves the active payload action and alternative;
  checked payload preserves the checked value action. The overlay and linear
  resource verifiers use one cast-specific
  `preservesUnderlyingObligation(sourceResource, destinationComponent,
  routeProof)` predicate, reject any route whose static marker transfer falls
  outside the closed table or whose underlying generation/action mapping is
  not proved, and record the single preserved resource rather than creating a
  second resource. A missing or ambiguous cast proof fails closed before
  ownership analysis; discharge occurs exactly once at the final consuming
  event.
- **Resource discharge.** `detail::requirement` in
  `compiler/ownership/facts/resources.cc` returns the table's requirement
  directly. It must not reject an action merely because Copy is positive:
  `LinearOnly` admits a `LogicalDropDynamicAction` on an owned existential, and
  an owned existential whose static class is `None` but whose verified concrete
  closure carries cleanup or `Linear` obligation also admits the dynamic action
  required to discharge that obligation. `validDropAction` and the overlay
  validation check action presence and kind against the same class table plus
  the verified concrete closure: dynamic action is valid on an owned
  existential component whose static class is not `None` or whose concrete
  closure carries a cleanup or `Linear` obligation, and is rejected only on an
  owned existential whose static class is `None` and whose concrete closure is
  recursively drop-trivial with zero `Linear`/resource obligations; declared
  and builtin actions are invalid on `Copy+`, and an action-free component is
  valid only in `None` when no cleanup exists or in the action-free structural
  cases above. The linear solver consumes the same requirement, so a
  `LinearOnly` or `LinearAndLogical` component creates the corresponding Linear
  obligation whether or not it carries cleanup glue, and a concrete `Linear`
  obligation erased through a weaker static view is still created and
  discharged by the owned existential dynamic action.
- **Executable MIR verification.** Tests must exercise all four Copy/Linear
  combinations through the checker, HIR, verified executable MIR ownership
  overlay, drop-discharge inventory, native action adapter, and `NativeDropAction`
  list, covering an owned existential, a structural aggregate, a `DynErase` and
  `DynUpcast` cast, and resource discharge. Both `Copy+ && Linear-` (no cleanup)
  and `Copy+ && Linear+` (Linear obligation, with dynamic action for an owned
  existential) must be asserted, together with both `Copy-` combinations, so
  the producer and every verifier are checked against one classification.
  Cast tests must check cast-specific preservation of the underlying obligation
  and generation for `DynErase`, `DynUpcast`, `UnionInject`, `CheckedPayload`,
  and identity routes, and reject class-only or ambiguous routes. Aggregate
  fold tests must include nested owned existentials inside tuples, objects,
  arrays, and error unions, asserting a complete folded component list and
  exactly one `NativeDynamicDrop`, native drop action, and LIR dynamic drop call
  per generation (no missing action and no duplicate discharge from a parent
  builtin expansion).

### The Fourteen Value Shapes

The closed `TypeDataTag` domain includes sixteen semantic type branches; four
(`TypeParameter`, `Intersection`, `InterfaceBound`, `InterfaceSelf`) are type
system forms that are not concrete value carriers and are handled under
generic boundaries below. The fourteen value-forming shapes and their
normal-path contracts are:

| # | Shape | Semantic branch | Stage | Normal-path cleanup contract |
|---|---|---|---|---|
| 1 | Primitive | `PrimitiveTypeData` | Baseline | No destructor. Copy policy and linear marker rules determine whether an obligation exists; no runtime cleanup is emitted. |
| 2 | Reference | `ReferenceTypeData` | Baseline | Non-owning borrow. Never drops the referent. Copy/linear obligations follow the reference marker policy; no cleanup action is emitted for the referent. |
| 3 | Raw pointer | `RawPointerTypeData` | Baseline | Non-owning unsafe address. Never drops the pointee. The pointer value has no cleanup. |
| 4 | Function pointer | `FunctionTypeData` | Baseline | Bare code address with no environment. Never drops. Closure environments are represented as tuples in row 8. |
| 5 | Nominal struct | `NominalTypeData` with `DefinitionKind::Struct` | Baseline | If one `deinit` member exists and is proved to be the verified authoritative cleanup recipe covering the whole aggregate storage and recipe (the authoritative whole-aggregate coverage proof above), call it as the maximal action and suppress field emission. Otherwise retain and drop stored fields in reverse declaration order using projected field paths; an unproved `deinit` may not hide any child field obligation. Zero-sized fields occupy no physical storage and use the sentinel receiver contract below when a declared or nested cleanup applies. |
| 6 | Nominal enum | `NominalTypeData` with `DefinitionKind::Enum` | Baseline | Tagged layout has an i32 tag at physical field zero and payload fields after it. Drop only the active variant's payload, guarded by `SwitchInt`/`Downcast` variant checks; variants sharing a physical payload slot remain guarded by the active tag. A declared nominal destructor is maximal only when that same authoritative whole-aggregate coverage proof applies; otherwise drop the active variant payload and retain descendant obligations. |
| 7 | Nominal class | `NominalTypeData` with `DefinitionKind::Class` | Baseline | A class reference value does not own its instance fields inline; structural field cleanup is skipped. A declared `deinit` is still the maximal action only under that same authoritative whole-aggregate coverage proof. Instance release and deallocation are outside this RFC. |
| 8 | Tuple and closure capture tuple | `TupleTypeData` | Baseline | Drop elements in reverse element order. Closure environments are tuples (`HirClosureVerifier` reads `TupleTypeData`; `recursive-hir-closures.cc` interns the capture tuple). `Move` captures drop normally; `Copy` captures are trivial; `SharedReference` and `MutableReference` captures do not drop referents. |
| 9 | Fixed array | `FixedArrayTypeData` with `length <= 64` | Baseline | If the element is semantically unit and has no drop obligation, no storage and no cleanup. Otherwise drop elements in reverse index order; a zero-sized element type with a declared `deinit` or nested cleanup obligation must not be skipped as unit and drops each element with its aligned sentinel receiver. An element instance may share the read-only module-global sentinel across overlapping lifetimes only when it meets the exact Single shared-sentinel read-only exception (strictly immutable across the concrete `deinit` and every target/ancestor interface dynamic method receiver, and strictly address-unobservable); every other coexisting element instance, including multiple simultaneously live cleanups from nested destructor invocation or a loop carrying two elements, receives its own independent `FrameSentinelStorage` slot (writable when required by the receiver union) or lowering fails closed, never borrowing parent aggregate actual storage and never sharing a writable module global. A length above `kMaxNativeFixedArrayLength` (64) fails closed in `carrier`/`expandBuiltin`; a zero-length array is unit. |
| 10 | Structural object | `ObjectTypeData` | G4.1 | Reject non-`Required` fields for value carriers. HIR rejects optional object fields for parameters, returns, and nested containers traversed by `containsOptionalObjectSemanticType` (Object, Tuple, FixedArray, and Union, not Nominal fields) with ZOM4099; an optional object nested under a Nominal field is rejected later by the carrier and drop overlay. Discover cleanup components through `hasDropComponent` and `scopedDropTypes`, project fields in stored canonical `ObjectTypeData.fields` vector order (sorted by encoded field-name key) with variantless positional indices, validate them in `validDropField` and `verifyMirStructure`, and drop the actual initialized field set in reverse canonical vector order. Field initialization follows source/literal order, while the RFC 0069 amendment to Chapter 14 fixes cleanup to reverse canonical key order over flagged fields; a partially initialized object drops only flagged fields regardless of canonical position. Zero-sized fields with declared `deinit` use the non-null type-aligned sentinel receiver defined below, never parent aggregate storage. Object closure is shared by marker-proof drop-component discovery, drop-plan projection, overlay validation, HIR destructor-scope traversal, and LIR expansion; `ownedStructure` stays nominal-only. |
| 11 | Union and error union | `UnionTypeData` | G4.1 | Only a tagged error-union layout is admitted: i32 tag with zero for success and `1..n` for residuals in canonical key order, followed by one payload field per alternative. The drop plan projects each alternative in canonical order as a variantless positional field, reusing the tagged-aggregate fold and validation of nominal enums. Lowering resolves each alternative tag through `ModuleLowerer::unionAlternativeTag`, which requires a unique recorded error-union success role, and emits an i32 tag `SwitchInt` guard for every active alternative step; payload offsets resolve through `ModuleLowerer::extractionIndex` to `record.payloadFields[tag]`, and zero-sized payloads have no physical payload access (a zero-sized alternative with declared `deinit` uses the sentinel receiver). Missing or multi-role tagged layouts fail closed with `zc::none`; a bare untagged union fails in HIR with ZOM4099 and in `expandBuiltin`. Per-local multi-role disambiguation through `FunctionLowerer::localSuccesses` is a non-blocking follow-up. |
| 12 | Owned existential (`dyn`) | `ExistentialTypeData` | G4.2 | Carrier is `{ data: ptr(0), vtable: ptr(0) }`. Under the unified classification an owned existential receives `LogicalDropDynamicAction` whenever its static class is not `None` or its verified concrete closure carries a cleanup or `Linear` obligation, including `LinearOnly` (`Copy+ && Linear+`); only static `Copy+ && Linear-` over a recursively drop-trivial concrete closure has no action. The action calls the vtable's final drop-glue slot at canonical index `M + A` with a non-null data pointer (a typed aligned sentinel for a zero-sized concrete payload). `&dyn`, `&mut dyn`, and raw pointers to `dyn` are non-owning and never emit this action. |
| 13 | Slice | `SliceTypeData` | Out of scope | Non-owning view with carrier `{ data: ptr(0), length: ptrSizedInteger }`. Never drops elements. It has no drop glue even when the element type has cleanup. |
| 14 | Dynamic array | `DynamicArrayTypeData` | Out of scope, blocked on F3 | Owned container whose element cleanup will eventually require a length-aware reverse-index walk. Dynamic array codegen remains fail-closed; no drop action is admitted until F3 delivers the value carrier and lifetime contract. |

The following forms are outside the fourteen value shapes and remain
fail-closed under this RFC:

- `TypeParameterTypeData`, `IntersectionTypeData`, `InterfaceBoundTypeData`,
  and `InterfaceSelfTypeData` are not concrete value carriers. Generic
  instantiation and monomorphized type substitution are blocked on E1; drop
  glue is generated only for concrete monomorphized types once E1 exists.
- Unwind landing pads and exception cleanup are G3 and RFC 0046. G4 does not
  emit landing pads, does not change `MirCallTerminator::unwindTarget`, and
  does not depend on unwinding. The existing admitted flow subset admits only
  reducible CFG edges without unwind targets.
- Source `new`/`delete`, pointer-owning types, and deallocation are a separate
  language RFC. Drop thunks and structured glue never call
  `__zom_heap_dealloc`; deallocation must not be hidden inside drop glue.

### G4.1 Structural Object Closure

The recorded implemented baseline `8b9b167c` includes commit `413c08e0`
(PR #102), which already has the `ObjectTypeData` marker and cleanup branches,
union structural marker and step, object/union positional projections, overlay
and built-MIR validation, qualified optional-object HIR rejection, and
tag-guarded union lowering. The historical gap before that commit—at commit
`45ec8bfe`, the parent of `413c08e0`—was in cleanup discovery and projection,
not in `MarkerProofEngine::ownedStructure`. The contract below records and
verifies the implemented baseline closure and the remaining corrections, not a
reversal of the baseline:

1. **Keep `ownedStructure` nominal-only and fix `hasDropComponent`.**
   `OwnedStructure` is the nominal struct/enum descriptor:
   `OwnedStructure::Field` is `{ DefId definition, SemanticTypeId type,
   uint32_t payloadIndex }`, and `SemanticIdentifier` is not a field-marker
   representation in this structure. `ownedStructure` returns an empty
   `OwnedStructure` for every non-nominal type, including `ObjectTypeData`.
   Object fields carry no `DefId` and cannot populate `OwnedStructure::Field`;
   do not add an object branch to `ownedStructure`. Instead retain the
   object/union closure recorded at baseline `8b9b167c` and require
   `MarkerProofEngine::hasDropComponent` in `marker-proof.cc` to keep the
   `ObjectTypeData` branch that iterates `fields` in stored canonical vector
   order (the vector is sorted by encoded canonical field-name key, not source
   declaration order) and enqueues each field type, accepting only `Required`
   fields and returning `zc::none` (fail-closed) for an `Optional` field, and
   the `UnionTypeData` branch that iterates
   `alternatives` in canonical order and enqueues every alternative type; an
   empty alternative list contributes no component and yields false. A true result means at least one
   reachable component has a declared `deinit` or a `Linear` obligation; a
   false result means no cleanup component exists, while `zc::none` is a
   discovery failure that must propagate rather than being treated as false.
2. **Drop-plan field projection.** `storedFieldProjections` in
   `overlay-drop-plan.cc` handles `TupleTypeData`, `FixedArrayTypeData`,
   `NominalTypeData`, and the G4.1 `ObjectTypeData` and `UnionTypeData`
   branches. The `ObjectTypeData` branch reads
   `data.get<ObjectTypeData>().fields` directly, in stored vector order,
   validates each field's `FieldPresence` is `Required`, and rejects an
   `Optional` field by returning `zc::none`; it emits
   `MirProjection::positionalField(index, typeId, field.type)` for each field
   because object fields carry no `DefId` and cannot use
   `MirProjection::field`. The `UnionTypeData` branch reads
   `data.get<UnionTypeData>().alternatives` in canonical vector order and
   emits `MirProjection::positionalField(index, typeId, alternatives[index])`
   for each alternative; the projection has no variant
   (`!field.variant.isValid()`), mirroring the existing `NominalEnum` tagged
   payload path. Include both object and union cases in the `copyPositive`
   shortcut condition alongside tuple, array, and tagged aggregates: when the
   parent copy proof is positive, call `proofs.hasDropComponent(typeId)`; fail
   closed on `zc::none`, return an empty projection list when it is false, and
   continue child discovery when it is true.
3. **Overlay and built-MIR projection validation.** `validDropField` in
   `ownership-event-overlay.cc` handles `TupleTypeData`, `FixedArrayTypeData`,
   `NominalTypeData`, and the G4.1 object and union branches. The
   `ObjectTypeData` branch requires `!field.variant.isValid()`,
   `field.index < object.fields.size()`,
   `object.fields[field.index].presence == Required`, and field result type
   equal to `object.fields[field.index].type`. The `UnionTypeData` branch
   requires `!field.variant.isValid()`, `field.index < alternatives.size()`,
   and field result type equal to `alternatives[field.index]`. Reject a
   variant-bearing projection, an out-of-range index, an optional object
   field, or a type mismatch. `verifyMirStructure` in
   `compiler/mir/built-mir.cc` performs the equivalent validation for both
   `ObjectTypeData` (variantless, in-range, `Required`, matching type) and
   `UnionTypeData` (variantless, in-range, matching alternative type)
   positional projections so invalid object or union projections fail before
   ownership analysis.
4. **HIR destructor-scope discovery.** `HirBuildContext::scopedDropTypes` in
   `compiler/hir/build/recursive-hir-destructors.cc` traverses
   `TupleTypeData`, `FixedArrayTypeData`, `NominalTypeData`, and the G4.1
   object and union branches. The `ObjectTypeData` branch enqueues each field
   type in stored canonical `ObjectTypeData.fields` vector order, and the
   `UnionTypeData` branch enqueues every alternative in
   canonical order, then the walk continues without requiring a nominal
   definition. This keeps destructor receiver and nested nominal-definition
   discovery consistent with `hasDropComponent` and prevents object or union
   fields from disappearing from HIR scoping; optional object fields are
   already rejected at the qualified HIR boundary described in item 8
   (`Object`, `Tuple`, `FixedArray`, and `Union`, not `Nominal` fields; nominal
   nested cases fail closed later in the carrier and drop overlay).
5. **Accurate drop-plan action condition.** `foldProjectionTree` in
   `overlay-drop-plan.cc` selects its branch from the unified
   `ObligationClass` classification of the root only to describe the root
   node's own direct obligation; the root classification never suppresses,
   discards, or replaces descendant components. A direct declared deinit is
   maximal only when it is the verified authoritative cleanup recipe covering
   the whole aggregate storage and recipe; `None` and `LinearOnly`
   (`Linear+`/`Copy+`) roots retain every child component carrying cleanup,
   dynamic, or Linear obligations, including nested and active error-union
   branch obligations, so no `None` or `LinearOnly` root emits a result that
   drops its children. `LinearOnly` emits an action-free root component
   alongside the retained children when all immediate structural children are
   `Copy+`; `LogicalOnly` and `LinearAndLogical` retain declared-deinitializer,
   child-fold, and `LogicalDropBuiltinAction` behavior, emitting the builtin
   action only when no retained child component carries a drop action. Object
   and union cleanup therefore rely on the fixed field-projection and
   `hasDropComponent` discovery so their children are present for the unified
   fold; no union-specific bypass or direct-action marker is added to
   `ProjectionQueryNode` or `foldProjectionTree`. Inactive union alternatives
   are skipped at lowering by the tag guards described under the union closure
   section.
6. **LIR expansion and existing fail-closed final check.**
   `ModuleLowerer::expandBuiltin` in `lir-drop-lowerer.cc` already has
   explicit good cases for `TupleTypeData`, `FixedArrayTypeData`, and
   `NominalTypeData`. Add an `ObjectTypeData` branch that pushes fields in
   stored canonical `ObjectTypeData.fields` vector order and pops them in
   reverse, reusing `orderedFieldIndex` and the object support in
   `carrierFor`. Do not change the semantics of the
   final `else if`: it returns `false` when `id == drop.place.resultType()`
   for any remaining root type and when any remaining non-root type has a tag
   other than `Primitive`, `Reference`, `RawPointer`, or `Function`; only
   non-root leaf types fall through. G4 preserves this fail-closed guard.
   `SliceTypeData` and `DynamicArrayTypeData` are not admitted drop targets;
   `UnionTypeData` uses the tagged branch below, checking `carrier(id)` and
   `unionAlternativeTag(id, alternatives[i])` before pushing the canonical
   alternative positional projections; `ExistentialTypeData` uses the dynamic
   branch below.
7. **Deterministic order and partial initialization.** The current normative
   Chapter 14 clause at `docs/spec/chapters/14-memory-management.md:150` states
   that aggregate cleanup runs in reverse initialization order and that a
   partially initialized aggregate drops exactly the initialized prefix in
   reverse order. That initialization-order/prefix rule is **not** the order
   implemented for structural objects at the recorded baseline, and this RFC
   explicitly **amends that Chapter 14 clause for structural objects** to the
   following contract: the authoritative structural-object cleanup order is
   the reverse of the stored canonical `ObjectTypeData.fields` vector order,
   applied to the actual set of initialized fields. That vector is the
   canonical field order produced by
   `compiler/checker/facts/signature-source-type.cc:494` sorting fields by
   encoded canonical field-name key with a duplicate-key rejection, not
   source declaration order or object-literal order. The producer
   (`hasDropComponent`, `storedFieldProjections`, `validDropField`,
   `verifyMirStructure`, `scopedDropTypes`, and `expandBuiltin`) and the tests
   (`mir-to-lir-test.cc` and `ownership-event-overlay-test.cc`) use this same
   canonical order. Drop flags track positional field places through the
   existing `containsDropPlace`/`sameDropPlace` matchers, which compare
   `PositionalField` index and type in canonical vector positions. A
   partially initialized object drops the actual initialized field set in
   reverse canonical vector order under the amended clause: each field's
   initialization/drop flag decides membership, so an initialized field after
   an uninitialized canonical position is still dropped, and an
   uninitialized field is skipped even when its declaration or literal
   position differs from its canonical position. The amendment changes only
   the structural-object ordering rule; the implementation change that lands
   with this RFC must update Chapter 14 in the same change and retain
   regression fixtures whose source/literal initialization order differs from
   encoded field-name key order and whose initialized set is not a canonical
   prefix.
8. **Optional object HIR rejection.** `containsOptionalObjectSemanticType`
   in `compiler/hir/hir-internal.{h,cc}` walks a semantic type transitively
   through `ObjectTypeData` fields, `TupleTypeData` elements,
   `FixedArrayTypeData` element, and `UnionTypeData` alternatives and returns
   true when any `ObjectTypeData` has a non-`Required` field. It does not
   traverse `NominalTypeData` fields; an optional object nested inside a nominal
   field is rejected later by the carrier and drop overlay fail-closed checks
   (`hasDropComponent`, `storedFieldProjections`, `validDropField`,
   `verifyMirStructure`, `expandBuiltin`) rather than by this recursive HIR
   predicate. This qualified boundary is reused wherever this RFC states the
   optional-object rejection scope.
   `collectCallableHeader` in
   `compiler/hir/build/collect-callable-header.cc` calls it for the success
   type and every parameter type and rejects a matching callable through
   `unsupported()` (`UnsupportedSourceConstruct`, surfaced as ZOM4099) before
   HIR/MIR construction. `RecursiveBodyBuilder::supportsValueType` in
   `compiler/hir/build/recursive-hir-builder.cc` adds an `ObjectTypeData`
   branch that accepts only `Required` fields whose types are recursively
   supported, rejecting an optional object field or an unsupported nested
   field at every remaining HIR value-type use site with ZOM4099. This
   complements drop-time fail-closed checks: `hasDropComponent` returns
   `zc::none` for an optional field, `storedFieldProjections` and
   `validDropField` reject it, `verifyMirStructure` rejects an optional object
   projection, and `expandBuiltin` returns false for an optional field.

No new marker component step or canonical codec tag is required for objects:
`ObjectFieldStep` already has codec tag `0x02` in `signature-fact-records.cc`.
Union alternatives add the canonical `0x07` step tag described below.

### G4.1 Union And Error-Union Closure

**Semantic layout and role table.** `UnionTypeData.alternatives` is a
canonical set of alternative types. Error-union roles are keyed by
`ErrorUnionRole{valueType, successType}`: `errorUnionCarrierFor(valueType,
successType)` builds a tagged aggregate `{ tag: i32, payload fields }`, and
`errorUnionSuccesses[valueType]` can hold more than one recorded role in a
single module. Tag zero is the success component for the resolved
`successType`; tags `1..n` are residuals sorted by the canonical semantic type
key order defined by `flattenErrorUnionShape` and `errorUnionShapeOfType`.
Zero-sized payloads map to `kZeroSizedFieldIndex` in
`ErrorUnionCarrier::payloadFields`. `ModuleLowerer::isTagged` treats a type
with recorded error-union successes as tagged, while `carrierFor` resolves a
union carrier only when the module recorded exactly one success role for that
value type. That module-wide shortcut is not sufficient for drop lowering
when multiple roles exist.

**Marker structural proof.** Union structural derivation is part of the
verified G4.1 baseline shipped by PR #102; the bullets below record the exact
closed baseline contract and regression invariants without changing the Linear
policy model:

- At the recorded baseline `8b9b167c` the closed structural-subject enums
  already contain six subjects, including `Union = 0x06`, in both
  `CoreMarkerStructuralSubject` in `compiler/type/core-distribution.h` and
  `MarkerStructuralSubject` in `compiler/checker/facts/signature-facts.h`;
  `initialCoreMarkerPolicyTemplate()` in
  `compiler/type/core-distribution.cc:403-410` already constructs the six-entry
  vector `Tuple`, `Object`, `FixedArray`, `NominalStruct`, `NominalEnum`,
  `Union` (size 6), as implemented by PR #102 (`413c08e0`/`a57ffd7c`). This
  RFC records the six-item vector as the verified baseline implemented at
  `8b9b167c`. The core template has only `Copy`
  and `Send` structural policy
  entries; `Sync` is derived from `Send` by `marker-authority.cc`, and
  `marker-authority.cc` rejects any policy entry whose role is not `Copy` or
  `Send`. The Union entry lets Copy and Send (and thus Sync)
  propagate structurally through unions. There is no Linear structural policy
  entry, and this RFC does not add one: Linear remains explicit-impl-only, so
  a union is never inferred Linear solely from its alternatives.
- **Delivered baseline invariant (PR #102 at `8b9b167c`).** The policy codec
  and validators in `signature-facts.cc` and `signature-impl-source.cc` accept
  the `Union` subject tag at the end of the sorted six-subject closed set;
  `isStructuralSubject` in `core-distribution.{h,cc}`, the
  `MarkerStructuralSubject` encode/decode range checks (including the
  `isKnownEnum` bounds in `signature-facts.cc`), the marker-authority policy
  conversion, and the core-distribution unit tests cover it.
  `MarkerComponentStep` carries `UnionAlternativeStep` with canonical codec
  tag `0x07` and payload `{ uint32_t index }` (the index into the canonical
  `UnionTypeData.alternatives` vector), with the `Union` branch in
  `builtinMarker` in `signature-impl-source.cc`, and step clone, validation,
  and canonical record encoding in `signature-fact-records.cc`; the
  marker-proof structural oracle tests cover the subject and step. Copy/Send
  propagation through both branches visits every field or alternative in
  canonical order; presence validation for optional object fields is enforced
  at the HIR boundary (item 8) and in carrier and drop validation. In
  `marker-proof.cc` structural resolution, the `UnionTypeData` branch is
  marker-positive iff every alternative is marker-positive, with evidence
  emitted in canonical alternative order; an unsatisfied or negative
  alternative yields no positive structural proof, and an unresolvable union
  fails closed. These are baseline acceptance and regression invariants that
  later G4 work must keep green, not open implementation instructions.
  Extending Copy/Send derivation through this branch does not make Linear
  structural.

**Drop plan and positional projections.** Unions reuse the existing
tagged-aggregate field projection path that `NominalEnum` already uses:

- `storedFieldProjections` in `overlay-drop-plan.cc` adds a `UnionTypeData`
  branch that reads `data.get<UnionTypeData>().alternatives` in canonical
  vector order and emits
  `MirProjection::positionalField(index, typeId, alternatives[index])` for
  each alternative. The projection is variantless
  (`!field.variant.isValid()`) because union alternatives carry no `DefId`.
  Include unions (and objects) in the `copyPositive` shortcut condition
  alongside tuple, array, and tagged aggregates: when the parent copy proof is
  positive, call `proofs.hasDropComponent(typeId)`; fail closed on `zc::none`,
  return an empty projection list when it is false, and continue child
  discovery when it is true.
- `discoverProjectionNode` recurses into each alternative child through the
  ordinary child loop. `foldProjectionTree` follows the unified root and
  descendant rules without a union-specific bypass: root classification
  describes only the root's own direct obligation, `None` and `LinearOnly`
  roots retain every alternative child component carrying cleanup, dynamic, or
  Linear obligations (including active error-union branch obligations), a
  direct declared deinitializer is maximal only with verified whole-aggregate
  coverage, `LogicalOnly` and `LinearAndLogical` emit a
  `LogicalDropBuiltinAction` only when no retained child component carries an
  action, and an owned existential alternative follows the dynamic action
  path. Inactive alternatives are never addressed at lowering because each
  alternative child keeps its union positional projection and the LIR lowerer
  emits a tag guard for every such step.
- `validDropField` in `ownership-event-overlay.cc` adds a `UnionTypeData`
  branch for variantless positional projections: require
  `!field.variant.isValid()`, `field.index < alternatives.size()`, and field
  result type equal to `alternatives[field.index]`. `verifyMirStructure` in
  `compiler/mir/built-mir.cc` performs the same validation for both
  `ObjectTypeData` (variantless, in-range, `Required`, matching type) and
  `UnionTypeData` (variantless, in-range, matching alternative type)
  positional projections.
- `overlay-project.cc` and `compiler/ownership/facts/init.cc`
  (`hasCompleteInitializationPlans`) admit `MirRvalueKind::ErrorUnion` in the
  initialization rvalue set so error-union assignments receive logical drop
  plans and complete initialization-plan verification.

No new `MirPlace` projection codec tag is required: union alternatives reuse
the existing `PositionalField` encoding, and `validDropField` and
`verifyMirStructure` validate it before ownership analysis and LIR lowering.

**Tag-guarded tagged lowering.** `expandBuiltin` adds a `UnionTypeData` branch
and union tag resolution stays module-unique and fail-closed:

1. `ModuleLowerer::unionAlternativeTag(unionType, alternative)` in
   `lir-error-lowering.cc` resolves a union alternative to its canonical tag
   only when `errorUnionSuccesses` holds exactly one recorded role for the
   union type. The success alternative maps to tag zero; residual alternatives
   resolve through `errorUnionShapeOfType` in canonical key order (`1..n`). A
   missing role, more than one recorded role, an unbuildable shape, or an
   alternative outside the recorded shape returns `zc::none` (explicit
   fail-closed). Per-local disambiguation through
   `FunctionLowerer::resolveLocalCarriers`/`localSuccesses` is a non-blocking
   follow-up described under Open Questions; G4.1 fails closed when a union
   value type carries multiple module roles.
2. `ModuleLowerer::expandBuiltin` adds a `UnionTypeData` branch after its
   tuple, array, and object branches. It validates `carrier(id)` and
   `unionAlternativeTag(id, alternatives[i])` for every alternative in
   canonical order, returning `false` when either resolution fails, and pushes
   `MirProjection::positionalField(i, id, alternatives[i])` for each
   alternative. Pop order emits each alternative's cleanup in reverse
   canonical order, and the final `else if` fail-closed guard is unchanged.
3. `FunctionLowerer::guardVariants` in `lir-drop-lowerer.cc` emits the active
   tag guard for every union alternative step in the drop place path.
   `isUnionAlternativeStep` recognizes a `PositionalField` step with no
   variant whose input type data is `UnionTypeData`. For each such step,
   `guardVariants` loads the i32 tag at the tagged layout's physical field
   zero and emits a `SwitchInt` guard whose single explicit arm matches
   `unionAlternativeTag(inputType, step.resultType())`; the default arm skips
   to the continuation so an inactive alternative's payload is never read or
   dropped. `ModuleLowerer::isTagged(inputType)` must hold. `lowerDrop` counts
   each union alternative step in its guard budget, so chained guards for
   nested unions or enums skip outer-guard failures before any inner tag load
   or cleanup call.
4. `ModuleLowerer::extractionIndex` in `lir-legalization.cc` maps a union
   positional field index to the physical payload offset. It requires the
   field index to be within `alternatives`, the requested result type to match
   `alternatives[field]`, a resolvable `unionAlternativeTag(source,
   alternatives[field])`, exactly one recorded success role in
   `errorUnionSuccesses[source]`, and a matching
   `errorUnionCarriers[ErrorUnionRole{source, successes[0]}]` record; it then
   returns `record.payloadFields[tag]`. Any failed prerequisite returns
   `zc::none`, so lowering fails with `InvalidMir`/`UnsupportedFeature`.
   Zero-sized payloads resolve to `kZeroSizedFieldIndex` and perform no
   payload storage access.
5. A bare untagged union parameter or return type fails before native
   lowering: `collectCallableHeader` rejects structural unions with
   `unsupported()` (ZOM4099), and a hand-built untagged union
   `NativeBuiltinDrop` fails closed in `expandBuiltin` because `carrier(id)`
   and `unionAlternativeTag` both return `zc::none`.

The active payload cleanup happens before the continuation; tag arms are
deterministic and do not iterate a hash map, and nested aggregates, tuples,
objects, arrays, and error unions inside the active payload use the same
canonical cleanup order rules (nominal fields in reverse declaration order,
structural object fields in reverse canonical `ObjectTypeData.fields` vector
order). `ResolvedDrop` needs no new role field: the
LIR lowerer carries the tag guard in the projected place path and resolves the
module-unique role at guard emission and extraction. This keeps the change
scoped to the ownership overlay, built MIR validation, LIR lowering, and the
checker marker schema.

### Zero-Sized Destructor Receiver Contract

A zero-sized object field, zero-sized union or error-union alternative, zero-sized
fixed-array element, zero-sized root value, or zero-sized erased concrete payload
has no physical storage (`kZeroSizedFieldIndex` or a unit carrier). When such a
component's type declares `deinit` or carries nested cleanup that needs a
receiver address, lowering must pass a dedicated sentinel receiver, never the
parent aggregate's actual storage or an address computed as
`base + index * 0`. A zero-sized receiver instance is distinct from parent
aggregate storage and from every other live receiver instance, except that
instances meeting the exact Single shared-sentinel read-only exception
(strictly immutable: no writable receiver in the concrete `deinit` or any
dynamic method receiver of the target interface and reachable ancestor
interfaces, and strictly address-unobservable) may share the read-only
module-global sentinel across overlapping lifetimes. Every other coexisting
zero-sized receiver instance must receive its own independent
`FrameSentinelStorage` slot or per-generation payload slot guaranteeing a
unique address for the overlap, or lowering fails closed; a shared writable
module global remains forbidden.

**Identity and placement.** Every live zero-sized receiver instance that
requires a writable receiver or has observable address identity gets distinct
storage with at least one byte and its required alignment; only instances
satisfying the Single shared-sentinel read-only exception may share the
read-only module-global sentinel. The
sentinel identity key is the live instance: for function-local cleanup it is
the execution frame plus static drop site (function identity, block and
statement or drop-action ordinal) plus component path or fixed-array element
index; for an owned `dyn` payload it is the ownership generation and payload
slot defined under Payload storage. Two sibling fields, two array element
indices, sibling alternatives, a component and its parent, and two overlapping
live instances (for example recursion, a loop with two live values, or two
simultaneously live erased values) must have unequal addresses, except that
instances satisfying the Single shared-sentinel read-only exception may share
the read-only global sentinel across overlapping lifetimes. Every other
overlapping zero-sized receiver instance must receive its own independent
`FrameSentinelStorage` stack slot (or an independent per-generation owned
`dyn` payload slot) guaranteeing a unique address for the overlap; if distinct
slots cannot be provided or proved, lowering fails closed with
`InvalidMir`/`UnsupportedFeature`. The same static
site may share storage across non-overlapping executions only under the Single
shared-sentinel boundary or the strictly disjoint proven-lifetime generation
rule below; writable or address-observable instances never share a writable
global, and each coexisting such instance gets independent storage. Erasure of
a zero-sized concrete type
uses a non-null sentinel tied to the erasure site, ownership generation, and
concrete type for the `dyn` data word. This one address has two distinct
roles that must not be conflated: it is (1) the erased payload address stored
in the fat pointer's `data` field, and (2) the receiver argument forwarded by
the drop thunk to the concrete cleanup. It is therefore not "only" a
destructor receiver. Direct structural cleanup that does not go through a
`dyn` uses the same kind of sentinel solely as the destructor receiver. The
sentinel must not reuse an untyped module-wide one-byte constant when the
concrete type requires greater alignment or a mutable receiver. Each sentinel
address is obtained from verified LIR storage metadata; for a direct drop it
is passed as the destructor receiver for that live instance, and for an
erasure it is additionally the authenticated payload data pointer in the
fat-pointer pair.

**Single shared-sentinel boundary.** A module-private read-only `GlobalData`
(`ReadOnly`, `private constant` in LLVM) sentinel is the sole exception that
may be shared across overlapping lifetimes among zero-sized receiver instances,
and only when the value is immutable and its address identity is strictly
unobservable (neither mutable nor alias identity). Immutable means the
concrete `deinit` receiver, if declared, and every dynamic method receiver of
the target interface and every reachable ancestor interface contain no
writable receiver (all receiver parameters in that union are shared `&T`
references). Instances meeting this exact immutable-and-address-unobservable
exception may share the read-only global sentinel across overlapping lifetimes
(for example recursion, a loop with two live values, or two simultaneously
live erased values). A shared read-only sentinel is never used for any instance
that has a writable receiver in that union or whose address identity is
observable. Every other overlapping zero-sized receiver instance must receive
its own independent `FrameSentinelStorage` stack slot (or its own independent
per-generation owned `dyn` payload slot) guaranteeing address uniqueness for
the overlap; if distinct slots cannot be provided or proved, lowering fails
closed with `InvalidMir`/`UnsupportedFeature`. Nonsimultaneous instances may
reuse one slot only when the verifier proves their live intervals are strictly
disjoint and the slot is re-initialized before each use. A single shared
writable module global or shared writable sentinel is never admitted, and a
coexisting mutable or address-observable instance is never mapped to one shared
slot. This is the same boundary applied to the owned `dyn` erasure case below;
there is no second, looser sharing rule for payload pointers.

**Alignment.** The sentinel alignment is `max(1, align_of(T))`, where
`align_of(T)` is the verified semantic type layout alignment, represented as a
nonzero power of two and no larger than the target's maximum supported object
alignment. The carrier has at least one byte of storage so a distinct non-null
address exists even when the logical size is zero. A zero-sized type whose
required alignment cannot be represented by the target, or a concrete layout
past the target's alignment limit, fails closed in `carrier`/lowering with
`InvalidMir`/`UnsupportedFeature` rather than falling back to alignment one.

**Verified writable storage and alignment in LIR.** LIR must carry enough
metadata to emit and verify writable storage rather than treating every
sentinel as a private constant. Extend `lir::GlobalData` in
`compiler/lir/lir-module.{h,cc}` with `GlobalStorageClass { ReadOnly,
Writable }`, `uint32_t sizeBytes`, and `uint32_t alignmentBytes`. The LIR
verifier checks `sizeBytes >= 1`, `alignmentBytes` is a nonzero power of two no
larger than the target maximum, and `alignmentBytes` is compatible with the
carrier size; the LLVM translator emits `private constant` for `ReadOnly` and
`private global` (`isConstant == false`) for `Writable`, initializes writable
storage to zero, and applies `setAlignment(Align(alignmentBytes))` on every
global. Add a corresponding verified frame-storage record to `lir::Function`
(`FrameSentinelStorage {storageOrdinal, sizeBytes, alignmentBytes,
Mutability}`) plus `Statement::frameSentinelAddr(destinationOrdinal,
storageOrdinal)`; the verifier checks ordinal density, size/alignment, and
mutability, and the LLVM translator emits one function-entry `AllocaInst` per
record with `setAlignment`, zero-initialized on entry. A `GlobalAddr` or
`frameSentinelAddr` destination carries typed storage provenance recording the
storage identity, alignment, and mutability, so a receiver use cannot treat a
read-only global as mutable or pass an under-aligned carrier. A writable
`GlobalData` is never used as a zero-sized receiver sentinel; zero-sized
writable receiver storage is always `FrameSentinelStorage`.

**Mutability and overlapping live instances.** Mutability follows the union of
all receiver uses. For a direct zero-sized component the relevant receiver is
the declared `deinit` receiver parameter; for an erased concrete payload,
zero-sized or nonzero-sized, writability is derived from the union of the
concrete `deinit` receiver, if declared, and every dynamic method receiver of
the target interface and every ancestor interface reachable by `DynUpcast`.
If any receiver in that union is a mutable reference `&mut T`, the storage must
be writable with `max(1, align_of(T))` alignment: a `FrameSentinelStorage`
stack slot for a zero-sized receiver, or a writable local/per-generation
payload slot for an erased payload. A read-only `GlobalData`/`SharedConstant`
is never admitted when any receiver in the union requires writability. When
every receiver in the union is a shared reference `&T`, the receiver may use a
read-only module-private constant (`ReadOnly` storage, `private constant` in
LLVM) whose address is stable, shared only under the Single shared-sentinel
boundary; a read-only sentinel whose address identity is observable is still
given independent storage per live instance. Because recursion, loops, and
nested values can make instances overlap, each coexisting live instance that
requires a writable receiver or has observable address identity owns its own
distinct `FrameSentinelStorage` slot or own owned `dyn` payload slot; a shared
writable module global is never admitted, even when lowering believes the
static site has one live instance. Only nonsimultaneous instances with strictly
disjoint proven lifetimes may reuse one slot. If distinct live slots cannot be
proved, lowering fails closed with `InvalidMir`/`UnsupportedFeature`. A mutable
receiver never targets read-only storage, and a writable storage object is
never shared by two simultaneously live instances. A destructor without a
receiver reference parameter receives no sentinel argument. Any receiver type
that is not a reference to the owner type, or any attempt to pass a parent
address, fails closed.

**Shape coverage.** The contract applies uniformly to:

- **Structural objects and unions.** A zero-sized object field or a zero-sized
  union/error-union alternative with a declared or nested drop obligation uses
  its live sentinel receiver after any active-tag guard; the parent aggregate
  address is never used for that component. A sentinel for one field or
  alternative is distinct from the sentinel of every other field or
  alternative and from overlapping live instances, except that instances
  satisfying the Single shared-sentinel read-only exception may share the
  read-only module-global sentinel across overlapping lifetimes.
- **Fixed arrays.** `[T; N]` whose element `T` is zero-sized but carries a
  declared `deinit` or nested drop obligation is not skipped by the unit fast
  path. Lowering emits `N` element cleanups in reverse index order; element
  index `i` receives distinct storage for that index, except that instances
  meeting the exact Single shared-sentinel read-only exception (immutable
  across the concrete `deinit` and every target/ancestor dynamic method
  receiver, and strictly address-unobservable) may share the read-only
  module-global sentinel across overlapping lifetimes; every other live element
  instance, including multiple simultaneously live cleanups from nested
  destructor invocation or a loop carrying two elements, receives its own
  distinct `FrameSentinelStorage` slot (writable when required by the receiver
  union) or lowering rejects the case. Lengths above
  `kMaxNativeFixedArrayLength` (64), or element shapes whose zero-sized cleanup
  cannot be expanded by this rule, fail closed.
- **Owned `dyn` erasure.** `eraseConcrete` gives a zero-sized concrete type a
  non-null, type-aligned, mutability-correct data sentinel that is both the
  fat-pointer payload address and the receiver forwarded by the drop thunk.
  Writability follows the receiver-union rule above over the concrete `deinit`
  receiver and every dynamic interface/ancestor method receiver. A compile-time
  constant, recursively drop-trivial zero-sized concrete value whose receiver
  union is entirely shared `&` and whose address identity is not observable may
  use the shared read-only constant sentinel only under the Single
  shared-sentinel boundary and the `SharedConstant` preconditions. A
  runtime-computed drop-trivial value, any value with a mutable receiver in its
  union, or any value with observable address identity uses its own live
  payload slot (an independent `FrameSentinelStorage` slot or per-generation
  payload storage); a non-trivial zero-sized value uses its own live payload
  slot, never a shared writable global, and fails closed when it would escape
  or distinct live slots cannot be proved. Each coexisting mutable or
  address-observable instance has independent storage or is rejected. The drop
  thunk forwards the non-null data pointer to the concrete cleanup, and a
  zero-sized concrete value with a mutable receiver receives writable storage,
  never a read-only global. The same receiver-union writability rule and
  payload-slot rules apply to nonzero-sized erased payloads.
- **Native invocation and direct lowering.** A direct drop lowering of a
  zero-sized root, field, alternative, or array element addresses the verified
  `GlobalData` or frame sentinel slot (`GlobalAddr` or `frameSentinelAddr`) and
  passes that pointer as the receiver; no path may pass the address returned for
  a parent storage slot with an unchanged offset. Native receiver tests execute
  lowered destructors and verify non-nullness, alignment, distinct live
  addresses for overlapping instances outside the read-only shared exception,
  read-only versus writable storage class, and absence of parent or sibling
  corruption.

**Recorded baseline implementation status at `8b9b167c`.** At the recorded
implemented baseline, `FunctionLowerer::lowerPlace` leaves the current slot
and offset unchanged when a projection resolves to `kZeroSizedFieldIndex`, so
`addressSlot` and `lowerDrop` pass the parent aggregate slot address (or
accumulated parent offset) as the receiver. The baseline already projects
nonzero-sized components to their projected field address; the contract above
replaces that baseline parent-slot fallback for zero-sized components.
Correcting that path and covering erasure, fixed-array elements, and direct
native invocation is a required acceptance item before G4.1 and G4.2 drop
acceptance. Tests must assert the receiver address is non-null, satisfies
`max(1, align_of(T))`, is never the parent aggregate address, and is unequal to
sibling addresses for every instance outside the exact Single shared-sentinel
read-only exception (strictly immutable across the concrete `deinit` and every
target/ancestor dynamic method receiver, and strictly address-unobservable);
exception instances may share the read-only module-global sentinel address
across overlapping lifetimes, while every other coexisting instance has an
independent `FrameSentinelStorage` slot (or per-generation payload slot) or
fails closed, and no shared writable module global is admitted. Tests also
assert the storage distinguishes read-only from writable storage and that a
destructor side effect cannot corrupt parent or sibling storage; unsupported
alignment or array cases must fail closed.

### G4.2 Dynamic Dispatch For Owned `dyn`

**Owned versus non-owning `dyn`.** A `ReferenceTypeData` whose referent is
`ExistentialTypeData` (`&dyn I` or `&mut dyn I`) is a non-owning borrow. Its
carrier is a reference; dropping it never drops the referent. A
`RawPointerTypeData` to an existential is likewise non-owning and never drops.
Only a direct `ExistentialTypeData` value has an owned carrier:

- layout: two words `{ data: ptr(0), vtable: ptr(0) }` as defined by
  `carrierFor` and Chapter 3; `size = 2 * ptr_size`, `align = ptr_align`;
- `data` points to the erased concrete value and is non-null for a well-formed
  value; a zero-sized concrete payload uses the type-aligned, mutability-correct
  sentinel defined under Zero-Sized Destructor Receiver Contract;
- `vtable` points to a static immutable per-(concrete type, principal
  interface) table, at the post-prefix slot-zero address defined below.

The drop-plan producer must not inspect through a reference or raw pointer to
an existential when looking for a dynamic drop action.

**Closed interface instance identity and vtable layout.** Chapter 3 fixes the
visible layout; G4.2 makes it exact for LIR and LLVM while preserving the
existing opaque-table behavior where it is sound. A bare `DefId` is not a
sufficient key for a generic interface: `I<i32>` and `I<u64>` have different
closed method layouts, ancestor instantiations, and vtable slots. Define one
canonical closed-interface instance key and use it everywhere a layout,
vtable, or slot load names an interface:

```text
struct InterfaceInstanceId {
  identity::DefId interfaceDefId;
  zc::Vector<SemanticTypeId> arguments;  // canonical closed type arguments
};
```

`InterfaceInstanceId` must be copied from a closed interface instantiation
resolved by `closedInterfaceHierarchy` in
`compiler/checker/facts/closed-interface-hierarchy.cc:33`: every argument is a
concrete closed semantic type (not an open type, type parameter, or
unsubstituted argument), the argument arity equals the interface's generic
parameter count, and parent arguments are the substituted canonical
instantiations in the hierarchy's canonical parent order. Its canonical
equality and byte encoding include both `interfaceDefId` and the ordered
canonical argument type identities, matching the full `PrincipalKey`
(`{definition, arguments}`) in `compiler/lir/mir-to-lir-internal.h:133`, not a
bare definition identity. `lir::Vtable`, `InterfaceVtableLayout`, and
`Statement::vtableSlotLoad` all use `InterfaceInstanceId`; no bare `DefId`
interface key is admitted.

**`SemanticTypeId` context authentication.** `SemanticTypeId` is a
context-handle identity (`identity::ContextHandle<SemanticTypeTag>` in
`compiler/identity/semantic/type-id.h:47`) whose only issuing registry is the
session-owned `type::SemanticTypeStore` bound to one `SemanticContextBrand`.
It is not a global numeric type identifier and LIR must never authenticate a
type by its slot number alone. Every `InterfaceInstanceId` argument and every
`MarkerBitmapProof` concrete identity is resolved at the LIR boundary through
the module's authenticated `SemanticTypeStore`: the handle must be valid, its
context brand must equal the module lowering context (the same brand
`ModuleLowerer` receives from `LoweringMetadata` and that
`MarkerProofInput::from` authenticates at `marker-proof.cc:364-408`), its slot
must resolve to a registered canonical `TypeData`, and the resolved type must
be a closed concrete instance with no open type parameter or unsubstituted
argument. A handle from another context, an unregistered or stale slot, an
open or non-closed instance, or a canonical encoding mismatch fails closed
before any layout or bitmap record is published; the LIR verifier repeats the
authentication against the module metadata and rejects a foreign-context or
unresolvable identity with `VtableProvenanceMissing`/`VtableLayoutMismatch`.
This is the identity-layer boundary enforced by
`scripts/check-module-layering.py:99-101`: LIR may depend on `identity` and
`type`, but checker/HIR must not carry LIR target layout types.

Add a closed `InterfaceVtableLayout` table to `lir::Module` keyed by
`InterfaceInstanceId`:

```text
struct InterfaceVtableLayout {
  InterfaceInstanceId interfaceId;
  uint32_t methodSlotCount;       // M, principal-then-ancestor method slots
  uint32_t ancestorSlotCount;     // A, strict ancestor instances
  zc::Vector<InterfaceInstanceId> ancestorInterfaces;  // size A, strict order
  uint32_t totalSlotCount;        // checked M + A + 1
};
```

`lir::Module` stores the table in canonical order by the full
`InterfaceInstanceId` key, with exactly one entry per closed principal
instance, no duplicate keys, and an accessor that resolves a layout by the
complete key. For each entry, `M` is the total number of method slots in
principal-then-ancestor order from `vtableLayout`, `A` is the number of strict
ancestor instances in `closedInterfaceHierarchy` excluding the principal,
`ancestorInterfaces.size() == A`, and `ancestorInterfaces[k]` is the exact
strict ancestor `InterfaceInstanceId` (including its substituted arguments)
at the same order used by `upcastSlot` and `superVtableOrdinals`.
`totalSlotCount` is computed with checked unsigned addition; `M + A + 1`
overflow, a duplicate or unsorted entry, an ancestor list length mismatch, an
ancestor instance with different arguments, or an ancestor instance not
present in the closed hierarchy fails closed before the table is published.
The LIR module verifier independently rejects a layout whose `interfaceId`
arguments do not have canonical closed encoding, whose ancestor list does not
resolve to a layout, or whose totals disagree.

The `vtable` pointer in the fat pointer points to slot zero of the table.
Three prefix words precede slot zero at negative offsets relative to that
post-prefix pointer: `size: u64` at `-3 * ptr_size`, `align: u64` at
`-2 * ptr_size`, and `marker_bitmap: u64` at `-1 * ptr_size`. On the admitted
64-bit targets the prefix words are at `-24`, `-16`, and `-8` bytes from the
vtable pointer. The prefix words describe the erased concrete layout
(`concreteSizeBytes`, `concreteAlignment`) and the concrete type's positive
core-marker proof (`markerBitmap`).

`marker_bitmap` has a closed encoding. The only members are the four core
markers `core::marker::Copy`, `core::marker::Linear`, `core::marker::Send`,
and `core::marker::Sync`. Sort those four markers by the ascending unsigned
byte order of their canonical definition key encoding and assign bits `0..3`
in that order, least significant bit first; on the current key set this maps
all four bits directly and leaves bits `4..63` reserved as zero. If a future
closed marker set exceeds 64 members, lowering fails closed instead of
truncating. A set bit means the checker proved the positive marker fact for
the concrete erased type itself, not for the existential wrapper or the
interface.

**Checked proof producer and publication boundary.** The only producer of a
marker decision is the checked marker proof engine:
`MarkerProofEngine::prove(marker, concreteType)` in
`compiler/checker/body/marker-proof.cc:904-930`. It builds `MarkerProofInput`
through `MarkerProofInput::from(BodyCheckingInput)`
(`marker-proof.cc:369-408`), which authenticates the semantic context,
requester module, signature-facts revision, marker-policy revision, frozen
coherence view, parsed-module digest, and semantic type store; `prove`
independently resolves each query and compares canonical encoded
`MarkerFact` records before returning `MarkerProofPositive`,
`MarkerProofNegative`, or `MarkerProofUnsatisfied` (or an invariant rejection).
The publication boundary is `CheckedModuleBuilder::build` producing
`VerifiedCheckedModule` (`compiler/hir/checked-module.{h,cc}`), together with
the verified `VerifiedSignatureFacts` and `FrozenCoherenceView` it carries and
the published `CheckedFactsRevision`.

**Target-independent checker/HIR publication.** At that boundary the checker
publishes an immutable, capability-constructed `CheckedMarkerDecisionSet`; it
is target-independent and contains no LIR type, no `MachineLayout`, and no
target data-layout digest. For each of the four closed markers in canonical
key order it records the exact `MarkerFactKey{marker, concreteType}`, the
verified three-state decision (`Positive`, `Negative`, or `Unsatisfied`), the
canonical encoded `MarkerFact` digest when a fact exists, and the
requester/snapshot identity. `CheckedModule`/`VerifiedCheckedModule` expose
only this decision set and its revisions; the HIR handoff follows the enforced
dependency direction in `scripts/check-module-layering.py:99-101` (`hir` may
depend on `checker`/`type`/`identity`, never on `lir`). `LoweringMetadata`
carries the decision set only as a borrowed verified record; a raw
`uint64_t` bitmap, a caller-constructed record, or any target layout value is
never accepted at this boundary.

**LIR target binding and bitmap assembly.** The LIR lowering layer is the only
phase that combines the target-independent decisions with target layout.
`ModuleLowerer` resolves the concrete type through its authenticated
`SemanticTypeStore`, obtains the selected target's `MachineLayout
{sizeBytes, alignment}` and canonical target-spec/data-layout digest, applies
the three-state bit rule below to derive `markerBitmap`, and constructs the
LIR-owned `MarkerBitmapProof` record. That record carries all of the following
and is validated before `ModuleLowerer` publishes a `lir::Vtable` and again by
the LIR verifier and LLVM translator:

- **Concrete identity and target layout:** the `SemanticTypeId concreteType`
  in the authenticated `SemanticContextBrand` and `ContextFingerprint`, the
  canonical encoded semantic type identity/digest in that context, and the
  concrete type's target-specific `MachineLayout {sizeBytes, alignment}` for
  the selected target. The layout is therefore an LIR/target binding, not a
  checker/HIR fact. A numeric type id reused in another context, a missing
  type lookup, or a canonical encoding mismatch fails closed.
- **Requester and proof snapshot:** `ModuleId requester`, semantic context
  brand, `ContextFingerprint`, `SignatureFactsRevision`,
  `MarkerPolicyRegistryRevision`, `CoherenceViewRevision`, and
  `CheckedFactsRevision`. `requester` must equal the module being lowered, and
  every revision must equal the current published facts; the four per-marker
  decision bindings must each be present exactly once and must match the
  `CheckedMarkerDecisionSet`, with no missing or extra core marker. The
  derived bitmap must have no bit outside the four derived bits
  (`(markerBitmap & ~0x0fULL) != 0` rejected as `VtableLayoutMismatch`).
- **Target layout identity:** the canonical target-spec identity/data-layout
  digest (`CanonicalTargetSpec` applied for the lowerer/LLVM module). The LIR
  module records the same authenticated target-layout identity and proof
  snapshot in a module-level metadata record; every vtable must carry one
  identical record. `ModuleLowerer` rejects a target mismatch before creating
  the `Vtable`; the LIR verifier rejects a module/vtable snapshot or target
  mismatch; and the LLVM translator verifies that the LLVM module's target
  data layout and concrete prefix layout match the authenticated record before
  emitting the global.

**Three-state bitmap rule.** The bit for each core marker is derived from the
verified decision, never from a default: a verified `Positive` decision sets
the bit to `1`; a verified `Negative` decision or a verified
`Unsatisfied` decision clears the bit to `0`. In particular, a type that
lacks a positive `Linear` proof is an ordinary `Unsatisfied`/negative decision
and yields a clear `Linear` bit; it is not a table-construction failure. Only
a missing decision, an unverified/absent proof, an error or invariant-rejected
proof, an unauthenticated/foreign-context identity, or a tampered snapshot
fails closed rather than defaulting a bit. Before `ModuleLowerer` publishes a
`lir::Vtable` (and again before LLVM emits its global and in the LIR module
verifier), the following metadata checks must pass:

- `(markerBitmap & ~0x0fULL) == 0`: all reserved bits `4..63` are zero, and
  the set/clear bits match the four verified three-state decisions exactly;
  each binding must name the same concrete identity, requester, snapshot, and
  target layout as the vtable/module metadata.
- `concreteAlignment` is nonzero, a power of two, and no larger than the
  target's maximum supported object alignment; `concreteSizeBytes` equals the
  verified concrete `MachineLayout.bytes` without truncation, is a multiple of
  `concreteAlignment`, and both values fit the target addressable size and the
  signed 64-bit prefix words without overflow.
- The concrete layout is fixed before vtable publication: a disagreement
  between `concreteSizeBytes`/`concreteAlignment`, the authenticated concrete
  identity, the target-layout identity, or the proof snapshot fails closed
  rather than being clamped, rounded, or emitted with a zero alignment.

Extend `lir::Vtable` in `compiler/lir/lir-module.{h,cc}` with explicit fields:
`InterfaceInstanceId interfaceInstance`, `uint64_t concreteSizeBytes`,
`uint64_t concreteAlignment`, `uint64_t markerBitmap`, the authenticated
`MarkerBitmapProof` decision digest/requester/snapshot/target-layout identity,
`uint32_t methodSlotCount`, `uint32_t ancestorSlotCount`, and a zero-based
`uint32_t dropThunkFunction` index consistent with `functionIndices`. Keep
`functionIndices` with exactly `M` entries and `superVtableOrdinals` with
exactly `A` entries. Empty method slots have exactly one null encoding:
`kNullVtableFunctionIndex`, the reserved `UINT32_MAX` sentinel; no `Maybe`
alternative is permitted. A real function index is valid only when it is less
than the module function count and is not the sentinel, and `dropThunkFunction`
is always a real non-sentinel index naming a callable internal thunk; each
drop-trivial concrete type identity has its own independent callable non-null
internal no-op drop thunk, reuse of that no-op thunk is allowed only across
multiple interface vtables or same-principal weakening views of that same
concrete type identity, sharing or reuse of any drop thunk (including a no-op
thunk) across different concrete type identities is rejected by the LIR module
verifier, and a null or sentinel drop slot is rejected.
`superVtableOrdinals[k]` is a valid
one-based dense vtable ordinal that resolves to a vtable whose
`interfaceInstance` equals `layout.ancestorInterfaces[k]` exactly, including
arguments, and whose canonical concrete source `SemanticTypeId` equals the
child vtable's concrete source type; it is never null, self-referential, out
of range, or built for a different concrete type.

Module-level field-by-field validation of each `lir::Vtable` against its
`InterfaceVtableLayout` rejects every mismatch:

- `vtable.interfaceInstance()` resolves to exactly one
  `InterfaceVtableLayout` entry by the full canonical
  `InterfaceInstanceId`, not a bare `DefId`;
- `methodSlotCount == layout.methodSlotCount` and `ancestorSlotCount ==
  layout.ancestorSlotCount`;
- `functionIndices.size() == M` and `superVtableOrdinals.size() == A`;
- every non-sentinel `functionIndices[i]` is a valid module function index,
  and each null entry is exactly `kNullVtableFunctionIndex`;
- every `superVtableOrdinals[k]` resolves to a valid vtable with
  `interfaceInstance` equal to `layout.ancestorInterfaces[k]`, whose canonical
  concrete source `SemanticTypeId` (the authenticated concrete identity of the
  target vtable, for example its `MarkerBitmapProof.concreteType`) is strictly
  equal to the child vtable's concrete source type, is non-self-referential,
  and agrees with the layout's strict ancestor instance order. The baseline
  lowerer at `compiler/lir/lir-module-lowerer.cc:1073-1077` already looks up
  every ancestor table through `vtable(source, ...)` with the same `source`
  concrete type; a module whose ancestor slot resolves to a table built for a
  different concrete type fails closed with `VtableLayoutMismatch`;
- the `MarkerBitmapProof` concrete identity, per-marker decisions, requester,
  snapshot, and target-layout identity match the module-level authenticated
  metadata and the bitmap bits;
- `dropThunkFunction` is a valid non-sentinel module function index whose
  function has internal linkage and signature `unit(pointer(0))`; external
  linkage, a sentinel index, a different arity or carrier, or a symbol in the
  reserved `__zom_` domain fails with `VtableDropThunkLinkageMismatch`,
  `VtableDropThunkSignatureMismatch`, or `VtableLayoutMismatch` as appropriate.
  Signature and linkage are necessary but not sufficient: the verifier must
  also authenticate the thunk's semantic binding to the transferred concrete
  type's cleanup recipe. The module metadata records one `DropRecipeBinding`
  keyed by `(concreteSourceTypeId, principalInterfaceId)`, where
  `principalInterfaceId` is the full closed principal `InterfaceInstanceId`;
  this key matches the `VtableKey{source, principal}` keying in
  `compiler/lir/lir-module-lowerer.cc:1033-1046`, and equivalently binds one
  binding to each published `lir::Vtable` ordinal one-to-one. The binding
  `DropRecipeBinding { concreteSourceTypeId, principalInterfaceId,
  vtableOrdinal, declaredDeinitTarget?, structuralComponentPlan,
  markerSnapshot }` names the exact declared `deinit` callable only when that
  declared `deinit` is the verified authoritative cleanup recipe covering the
  whole aggregate storage and recipe (the authoritative whole-aggregate
  coverage proof above); otherwise it names the verified canonical structural
  drop plan (the complete reverse-order component fold including every retained
  child action), and an unproved `deinit` may not hide any child obligation.
  The same interface may have multiple concrete
  implementations, and each concrete implementation binds its own recipe and
  own drop thunk; the binding is never shared merely because the interface
  matches. The selected thunk must be the module-local adapter whose body
  lowers that same recipe for that concrete type and proof snapshot; a thunk
  reused across different concrete identities (including sharing or reusing a
  drop-trivial concrete type's no-op drop thunk across different concrete type
  identities; every drop-trivial concrete type identity has its own
  independent callable non-null internal no-op drop thunk, reusable only across
  multiple interface vtables or same-principal weakening views of that same
  concrete type identity) or swapped between two concrete implementations of
  the same interface, a thunk whose body calls a different `deinit` target or
  omits a retained child component, or a binding whose concrete
  identity/snapshot disagrees with `MarkerBitmapProof` fails closed with
  `VtableDropThunkBindingMismatch = 0x25`. The thunk is therefore verified
  to implement the transferred concrete obligation, not merely to have the
  right function signature.

For a principal instance and its closed interface hierarchy, the canonical
slot array after the prefix is `M` method slots at `0..M-1`, `A` ancestor
vtable pointer slots at `M..M+A-1` in the same strict ancestor order, and the
final drop-glue slot at `M+A`. The total slot count is always
`M + A + 1 == layout.totalSlotCount`; `M` and `A` are properties of the
principal `InterfaceInstanceId` and its closed hierarchy, not of a module's
use sites. The canonical layout reserves all `A` ancestor pointer slots and
initializes them from ancestor tables built from the closed hierarchy;
`needsSuperVtables` no longer decides whether those slots exist, only whether
a local reader exists.

**Exact post-prefix addressing.** Let `base` be the start of the vtable
object, which is the prefix's `size` word. Every vtable pointer value—the fat
pointer's `vtable` field, the result of `VtableAddr`, and every ancestor slot
value—equals the post-prefix slot-zero address `base + 3 * ptr_size`, not the
struct base. Slot `i` is at exact address `vtablePointer + i * ptr_size`, with
checked multiply and add overflow; prefix word `k` is at checked
`vtablePointer - k * ptr_size` for `k` in `1..3`. `VtableSlotLoad` loads from
that exact post-prefix address for every role; `VtableAddr` returns field 3
slot 0 (`base + 24` on the admitted 64-bit targets); an ancestor slot points
to the target table's post-prefix slot-zero address, never its struct base.
The LLVM struct type `{ i64 size, i64 align, i64 marker_bitmap, [M + A + 1 x
ptr] }` is an emission representation of the same addresses, with checked
array length and byte-offset arithmetic; it is not permission to load from
the struct base. Count arithmetic for `M + A + 1`, `slotIndex * ptr_size`,
prefix offsets, and the array length is checked unsigned arithmetic and fails
closed on overflow.

- **Opaque and incomplete tables.** An incomplete opaque table with no local
  dispatch or upcast requirement remains allowed, and unavailable method
  entries are emitted as `kNullVtableFunctionIndex` / `ptr null` placeholders
  rather than omitted, so the prefix, all `A` ancestor slots, and the drop
  pointer at `M + A` stay at fixed offsets. If an incomplete table has a
  required dispatch or upcast reader, or an ancestor table needed for an
  ancestor slot cannot be built, lowering fails closed. Opacity never
  authorizes dispatching an unknown method, and the drop thunk is emitted for
  the concrete type even when method entries are placeholders.
- **Upcast.** Upcast remains zero-allocation and zero-copy: the data pointer is
  unchanged. For a strict-ancestor upcast (`targetPrincipal != sourcePrincipal`),
  only the vtable pointer is selected from the constant ancestor slot at index
  `M + (k - 1)` (or an equivalent compile-time constant target adjustment);
  loading that slot produces the target table's post-prefix slot-zero address
  and the exact ancestor `InterfaceInstanceId` recorded in
  `layout.ancestorInterfaces[k - 1]`, and the drop slot remains reachable at
  `M + A` in the target table. For a same-principal static-marker weakening
  (`targetPrincipal == sourcePrincipal`), the upcast performs zero
  `VtableSlotLoad` operations, performs no ancestor slot load, and reuses the
  original source vtable pointer unchanged (`expectVtableReuse` in
  `tests/unittests/compiler/lir/dyn-upcast-ir-test.cc:66-81`, exercised by
  `:111-147` and the zero-module-vtable binding-only synthetic case at
  `:187-204`; `FunctionLowerer::upcastExistential` at
  `compiler/lir/lir-function-lowerer.cc:388-409` calls `vtableSlotLoad` only
  when source and target principal keys differ). Both upcast forms preserve the
  embedded payload slot, obligation generation, concrete recipe and drop thunk
  slot, and concrete bitmap; the static-view-driven logical drop action is
  determined by the destination static class and concrete closure under the
  closed static-weakening table.

**Slot loads and verifier-owned typed provenance.** Add `enum class
VtableSlotRole : uint8_t { Method = 0x01, Ancestor = 0x02, Drop = 0x03 };` to
`compiler/lir/lir-module.h` next to `StatementKind`. Change the factory and
payload so `Statement::vtableSlotLoad` carries exactly
`(destinationOrdinal, vtablePointerOrdinal, interfaceId, role, slotIndex)`,
where `interfaceId` is the full `InterfaceInstanceId`:

```text
Statement::vtableSlotLoad(uint32_t destinationOrdinal,
                          uint32_t vtablePointerOrdinal,
                          InterfaceInstanceId interfaceId,
                          VtableSlotRole role,
                          uint32_t slotIndex);

struct VtableSlotLoadData {
  InterfaceInstanceId interfaceId;
  VtableSlotRole role;
  uint32_t slotIndex;
};
```

`VtableSlotLoad` does not carry or trust a self-reported `totalSlotCount`;
the verifier always resolves the total from `lir::Module`'s closed
`InterfaceVtableLayout` entry for the full `interfaceId`. Add closed fault
kinds after `RuntimePanicSignatureMismatch = 0x1b`:
`VtableSlotRoleMismatch = 0x1c`, `VtableLayoutMismatch = 0x1d`,
`VtableDropThunkSignatureMismatch = 0x1e`,
`VtableDropThunkLinkageMismatch = 0x1f`,
`VtableProvenanceMissing = 0x20`, `VtableProvenanceMismatch = 0x21`,
`VtableNullMethodCall = 0x22`,
`VtableDropCallSignatureMismatch = 0x23`,
`VtableCallRoleMismatch = 0x24`, and
`VtableDropThunkBindingMismatch = 0x25`.

The verifier owns the provenance proof; it does not trust a pointer label or
an interface id written on a load. Extend the LIR function/module ABI metadata
with typed dynamic provenance derived from verified semantic types at
lowering: each function parameter and return records an
`AbiProvenance` of `Opaque`, `OwnedDyn(InterfaceInstanceId)`,
`RefToDyn(InterfaceInstanceId, Mutability)`, or
`VtablePointer(InterfaceInstanceId)`, and each dynamic-valued parameter and
return additionally records verified atomic pair-relationship evidence
`AbiPairOrigin{I}` for its dynamic carrier; each frame local storage record
records the same typed shape for locals holding an owned existential, a
`&dyn`/`&mut dyn` reference, or a vtable pointer. The module verifier checks
that `OwnedDyn` corresponds to the two-pointer `{data, vtable}` carrier,
`RefToDyn` corresponds to a pointer carrier, `AbiPairOrigin{I}` matches that
carrier and `InterfaceInstanceId`, every `InterfaceInstanceId` has a closed
layout entry, and parameter/return metadata is complete and unique; missing
metadata is `Opaque`/unproven, never inferred from a bare pointer.

Local values have a verifier lattice `Unproven`, `Opaque`, `Conflict`, or one
of `FatPointer{I}`, `RefToDyn{I, mutability}`, `VtablePointer{I}`,
`FunctionSlot{I, role, slotIndex, nullable}` (where `I` is a full
`InterfaceInstanceId`). Transfer rules are:

- **Typed memory and pointer bases.** `TakeAddress(dst, localOrdinal)` yields
  `AddrOf(localOrdinal, StorageType)` where `StorageType` is the typed frame
  storage tree (`OwnedDyn{I}` is a two-word storage aggregate; `RefToDyn{I}`
  points to such storage; aggregate/object/tuple/array storage carries its
  typed field tree). `LoadField` and `StoreField` at an exact statically
  projected field path preserve typed provenance: loading the `data` word of
  `OwnedDyn{I}` storage yields `Opaque` data pointer, loading the `vtable`
  word yields `VtablePointer{I}` only from `OwnedDyn{I}` storage, and
  loading through `RefToDyn{I}` storage yields `FatPointer{I}` or its typed
  field. A `StoreField` into a typed vtable or fat-pointer cell requires a
  value of the matching provenance; storing an unproven pointer or a
  mismatched instance is `VtableProvenanceMismatch`. Arbitrary `LoadField`
  from an `Opaque` pointer, `offsetAddress`, pointer arithmetic, or an
  untyped byte view yields `Opaque`/`Unproven` and can never become a vtable
  base. A fat-pointer aggregate value or its address is never a vtable base;
  `VtableSlotLoad` on `FatPointer{I}`, `AddrOf(OwnedDyn{I})`, or an untyped
  pointer is rejected with `VtableProvenanceMismatch`.
- **Initialized-existential preconditions and paired load.** Before a typed
  memory load reads either word of an existential carrier to produce a
  payload pointer or a vtable pointer, the verifier must prove both:
  (a) the target storage is deterministically initialized on every reachable
  path to the load, using the same definite-assignment/initialization
  evidence the ownership overlay uses for the root plus projected place
  lattice; an uninitialized, partially initialized, or path-dependent cell is
  `Unproven` and the load is rejected; and (b) the payload word and the
  vtable word originate from one and the same initialized existential slot
  as a paired construction: the two loads must be traceable to the same
  `OwnedDyn{I}` storage generation (or to one proven `FatPointer{I}` value
  through `ExtractField`), with no intervening partial overwrite, store of
  one word from a different generation, or field-level replacement that breaks
  the pair. A payload pointer paired with a vtable from another slot,
  generation, or instance is `VtableProvenanceMismatch`; a load whose pairing
  cannot be established is `VtableProvenanceMissing`. Each paired load yields
  a verifier-owned pair origin `PairOrigin{rootStorageIdentity,
  ownershipGeneration}` (or the provenance identity of the source
  `FatPointer{I}` pair). The payload data pointer provenance, the vtable
  pointer provenance, and every `FunctionSlot` loaded through that vtable
  pointer carry the same `PairOrigin`. Copies and moves preserve
  `PairOrigin`; a CFG join preserves it only when all incoming edges agree;
  replacing one word without the other retires the old `PairOrigin` and
  requires a fresh paired initialization before either word or any slot loaded
  from it is used. Local `PairOrigin` construction has exactly two legal paths:
  (1) concrete construction from a concrete source value, where a complete
  `DynErase` or static `VtableAddr`-backed pair write resolves the payload
  operand's concrete type `T` from the checked erasure/cast fact or typed
  storage and the vtable operand's concrete source `SemanticTypeId` `S` from
  the module's authenticated `lir::Vtable`/`MarkerBitmapProof` (and full
  `InterfaceInstanceId` `I`), and requires `T == S` and a concrete identity
  matching `I`; and (2) receiver-side recomposition and upcast from an
  authenticated source pair (`PairOrigin`, or `AbiPairOrigin{SubI}` seeded at
  function entry), where `FunctionLowerer::upcastExistential`
  (`compiler/lir/lir-function-lowerer.cc:378-409`) extracts data word and
  source vtable word from one source carrier, takes the target vtable either
  through a same-origin `VtableSlotLoad` in the `Ancestor` role for a closed
  strict ancestor instance or by reusing the original source vtable pointer
  unchanged for a same-principal static-marker weakening, and recomposes
  through `FunctionLowerer::buildExistential` at
  `compiler/lir/lir-function-lowerer.cc:406-409` (two `insertField`
  statements, data then table). This second path inherits the source pair's
  origin proof: it requires no module vtable and does not re-resolve any
  payload or vtable concrete type, which is why cross-function chained upcasts
  `dyn Child` to `dyn Left`/`dyn Base` with the concrete type unknown in the
  receiving parameter functions (the baseline fixture module itself contains
  five vtables; `tests/unittests/compiler/lir/dyn-upcast-ir-test.cc:236-253`) and
  same-principal upcasts that reuse the incoming vtable
  (`dyn-upcast-ir-test.cc:111-147`, with zero module vtables in the
  binding-only synthetic case at `:187-204`) are legal; the destination static
  markers must be a subset under the closed static-weakening table with no
  enhancement and the underlying concrete obligation, recipe, generation, and
  bitmap retained. A complete pair write through concrete `DynErase` or static
  `VtableAddr`-backed `buildExistential` with a payload/vtable concrete-type
  mismatch fails `VtableProvenanceMismatch`; an unprovable concrete identity
  fails `VtableProvenanceMissing`, and in either case no `PairOrigin` is
  created and neither word is usable. On the receiver-side path, cross-pair
  recombination (data and table taken from different source pairs, slots, or
  generations), a non-same-origin ancestor slot load, or unauthenticated
  handoff fails `VtableProvenanceMismatch`/`VtableProvenanceMissing`. A lone
  first-word insert is not a complete pair and creates no `PairOrigin` until
  the second word is written with the matching source pair. Cross-call and
  return handoff uses the separate authenticated `AbiPairOrigin{I}` rule under
  Function parameter and return transfers; the receive-side local recomposition
  above consumes that evidence without turning it into local concrete-type
  resolution.
- **Direct and extracted vtable pointers.** `VtableAddr(dst, ordinal)` yields
  `VtablePointer{I, Static}` where `I` is the target vtable's
  `interfaceInstance` (full key) and the pointer carries no `PairOrigin`
  because it is a static table address, not an initialized existential slot.
  `ExtractField` of field 1 from a proven `FatPointer{I}` value yields
  `VtablePointer{I, pairOrigin}` with the source pair's origin; field 0 yields
  the `Opaque` payload pointer carrying the same `PairOrigin`. A projected load
  of the vtable word from proven `OwnedDyn{I}` storage yields
  `VtablePointer{I, pairOrigin}` for that storage generation, and loading the
  paired data word yields the payload pointer with the same `PairOrigin`. No
  other statement produces `VtablePointer`.
- **Function parameter and return transfers.** At entry, parameter locals are
  seeded from the function's authenticated parameter `AbiProvenance`. A
  `Call` terminator requires every argument provenance to match the callee's
  declared parameter provenance (same shape, full `InterfaceInstanceId`, and
  mutability for `RefToDyn`) and seeds the destination from the callee's
  return provenance; any missing, opaque, or mismatched transfer fails with
  `VtableProvenanceMissing` or `VtableProvenanceMismatch`. A `FatPointer{I}` or
  owned `dyn` parameter/return handoff uses the verified atomic pair evidence
  `AbiPairOrigin{I}` from the authenticated call/return ABI: a caller may pass
  or return only an operand that already carries a valid `PairOrigin` (from
  local construction or an earlier authenticated handoff) bound to that
  carrier, and the receiving function seeds a fresh local `PairOrigin` from
  the authenticated `AbiPairOrigin{I}` without re-proving the payload/vtable
  concrete type and without requiring any module vtable. A zero-vtable module
  may therefore forward an incoming `dyn` carrier unchanged, matching the
  baseline positive `tests/unittests/compiler/lir/dyn-mutable-return-ir-test.cc:514-529`
  (no module vtables or globals; the parameter carrier is returned unchanged).
  Passthrough, storage, dispatch, and upcast preserve the same-origin pair
  binding carried by `AbiPairOrigin{I}`; a strict-ancestor upcast from that
  incoming source pair follows the receiver-side recomposition path above with
  same-source data plus a same-origin `VtableSlotLoad(Ancestor)`, while
  same-principal static weakening reuses the source vtable with zero
  `VtableSlotLoad`/ancestor slot load, so neither re-resolves concrete types or
  requires a module vtable. Passing or returning an operand
  lacking verified `AbiPairOrigin{I}` pair evidence fails with
  `VtableProvenanceMissing`; splitting the pair into one word or recombining a
  data word and vtable word from different carriers, calls, or generations
  fails with `VtableProvenanceMismatch`. A return terminator (`ReturnLocal`,
  `ReturnAggregate`, or the other typed return forms) requires the returned
  value provenance to match the function's declared return `AbiProvenance`.
  `IndirectCall` and `ExternCall` carry typed parameter/return provenance where
  their checked signature has a dynamic shape; an untyped `ExternCall` cannot
  receive or produce `OwnedDyn` or `RefToDyn` provenance and fails closed if
  such a shape is required.
- **Role-safe slot loads.** A `VtableSlotLoad` with full `I`, `role`, and
  `slotIndex` requires `vtablePointerOrdinal` to prove `VtablePointer{I,
  pairOrigin}` with exact instance equality and non-nullness. Missing proof
  fails with `VtableProvenanceMissing`; a different instance, a `FatPointer`,
  an `OwnedDyn` address, a `RefToDyn`, or any other provenance fails with
  `VtableProvenanceMismatch`. The verifier resolves the unique layout for `I`;
  a missing table, checked-count overflow, or inconsistent total fails with
  `VtableLayoutMismatch`. The result `FunctionSlot` carries the same
  `pairOrigin` as its source vtable pointer; a slot loaded through a static
  `VtableAddr` keeps `Static` provenance and no `PairOrigin`.
- **Role ranges and results.** For `role == Method`, `slotIndex < M` is
  required; result is `FunctionSlot{I, Method, slotIndex, nullable,
  pairOrigin}`, where `nullable` is true if the known static table has
  `functionIndices[slotIndex] == kNullVtableFunctionIndex` or the table is
  unknown and any module vtable for the exact instance `I` has a null entry at
  that slot. For `role == Ancestor`, `M <= slotIndex < M + A`; result is
  `VtablePointer{layout.ancestorInterfaces[slotIndex - M], pairOrigin}` with
  non-null provenance and the same source pair's origin, and an ancestor slot
  is only ever consumed by a strict-ancestor upcast to produce a
  super-interface vtable pointer from that same source pair, never as an
  `IndirectCall` callee; same-principal static weakening reuses the source
  vtable and performs no ancestor slot load. For `role == Drop`, `slotIndex == M + A`;
  result is `FunctionSlot{I, Drop, slotIndex, nullable == false, pairOrigin}`.
  Any violation of the role-specific range fails with
  `VtableSlotRoleMismatch`; an index at or beyond `layout.totalSlotCount`
  fails with `VtableSlotOutOfRange`.
- **CFG joins, block parameters, and role-safe calls.** At every CFG join the
  verifier joins all reachable incoming local provenances. A join preserves a
  typed provenance only when every incoming edge agrees on the exact shape,
  full `InterfaceInstanceId`, mutability, `PairOrigin`, and (for
  `FunctionSlot`) role and slot index; otherwise it becomes `Conflict`, which
  every typed use rejects. Nullability is non-null only when all incoming
  paths are non-null. Any missing, uninitialized, or differently-typed path
  yields `Unproven` or `Conflict`. Loops iterate to a fixed point with
  non-entry states starting unproven, so an unresolved cycle cannot fabricate a
  proof. Block parameters, where represented, use the same rule: every
  incoming argument must prove the same exact typed provenance, `PairOrigin`,
  and non-nullness.
- **Two `IndirectCall` classes.** The LIR layer keeps two distinct call
  provenance boundaries and must not require every indirect call to come from
  a vtable slot. First, an ordinary function-pointer `IndirectCall` (a
  first-class function value or a closure code pointer) follows the existing
  validation path in `compiler/lir/lir-function-lowerer.cc:874-1078`: the
  callee's known physical signature is checked against the call arguments
  (parameter count and carrier types, including the closure capture
  parameters, at `:1044-1075`), the function pointer is materialized through
  `callPointer` at `:1077`, and the existing signature/carrier verifier faults apply.
  Its callee provenance is `Opaque`/a plain code pointer or a
  `FunctionPointer` shape seeded from a `FunctionSymbolAddr`; it is never
  required to be a `FunctionSlot`, and `VtableCallRoleMismatch` is not raised
  for it merely because it lacks vtable role metadata. Second, a virtual
  method dispatch or a dynamic drop call is an `IndirectCall` whose callee
  provenance must be `FunctionSlot{I, role, slotIndex, nullable, pairOrigin}`
  with a non-null `pairOrigin`, and whose call site must match the callee role
  exactly: a virtual method dispatch accepts only `role == Method`; a dynamic
  drop call accepts only `role == Drop` with return carrier `unit` and exactly
  one parameter carrier `pointer(0)`, otherwise
  `VtableDropCallSignatureMismatch`; an `Ancestor` slot is only ever consumed
  by a strict-ancestor upcast to produce a super-interface vtable pointer and
  is never an `IndirectCall` callee; same-principal static weakening reuses
  the source vtable and performs no ancestor slot load. A callee role that does not match its call site fails
  with `VtableCallRoleMismatch = 0x24`; a `nullable` method slot fails with
  `VtableNullMethodCall`; a `VtablePointer`, `FatPointer`, `Opaque`, plain
  function pointer, or `Conflict` target in a dispatch position fails with
  `VtableCallRoleMismatch`; and a callee without a `PairOrigin` (for example a
  slot loaded through a static `VtableAddr` or a value lacking verified
  initialization) fails with `VtableProvenanceMissing`. The call's receiver
  argument (`arg0`) must belong to the same initialized existential slot as the
  `VtableSlotLoad` that produced the callee: `arg0` must prove a payload
  pointer derived from the same `PairOrigin` as the callee (the paired `data`
  word load or an address-preserving copy of it), with no intervening partial
  overwrite, cross-object mix, or word from another slot or generation. A
  missing receiver pair proof fails with `VtableProvenanceMissing`; a receiver
  whose `PairOrigin` differs, including a receiver from another slot,
  generation, or concrete object, or a vtable pointer itself, fails with
  `VtableProvenanceMismatch`. This covers both dynamic drop `IndirectCall`
  (whose `arg0` is the data pointer extracted from the paired fat pointer) and
  virtual method dispatch. The lowering distinguishes the two classes from the
  checked call's provenance and `CoercionSite`/dispatch kind, and the LIR
  verifier enforces the corresponding boundary; an unproven pointer in a
  position the checker marked as virtual dispatch fails closed, while an
  ordinary function-pointer call retains its current signature checks. Callee
  and receiver provenance propagate through local copies and joins, so a
  copied drop-slot pointer remains role- and pair-checked and a copied ordinary
  code pointer keeps the ordinary path.

All construction points and affected tests move with this layout:
`compiler/lir/lir-module.{h,cc}` defines `InterfaceInstanceId`,
`InterfaceVtableLayout`, `MarkerBitmapProof`, `AbiProvenance`,
`VtableSlotRole`, `kNullVtableFunctionIndex`, and the `VtableSlotLoad`
payload; `compiler/lir/lir-module-lowerer.cc` computes `M`, `A`, checked
totals, prefix values, drop thunks, authenticated marker-bitmap proof and
target layout metadata, and ancestor instances; `compiler/lir/lir-function-lowerer.cc`
emits `VtableSlotLoad` full-instance/role/index data and typed ABI provenance
for dynamic dispatch, upcast, and erasure; `compiler/lir/lir-drop-lowerer.cc`
loads the `Drop` slot at `M + A`; `compiler/backend/llvm/llvm-translator.cc`
emits the prefixed struct, the field-3 slot-0 `VtableAddr`, null placeholders,
and internal drop thunks. Test expectations that inspect the old plain pointer
array must be updated in
`tests/unittests/compiler/backend/llvm-super-vtable-test.cc`,
`tests/unittests/compiler/backend/llvm-fat-pointer-test.cc`,
`tests/unittests/compiler/lir/dyn-upcast-ir-test.cc`, and
`tests/unittests/compiler/lir/extended-dyn-lir-test.cc`, alongside
`tests/unittests/compiler/lir/lir-module-test.cc`,
`tests/unittests/compiler/lir/lir-verifier-test.cc`,
`tests/unittests/compiler/lir/mir-to-lir-test.cc`,
`tests/unittests/compiler/lir/lir-fat-pointers-test.cc`, and
`tests/unittests/compiler/backend/llvm-translation-test.cc`. Tests must cover
distinct generic interface instances with different arguments, a fat-pointer
aggregate rejected as a vtable base, memory-loaded and projected vtable-field
access, parameter and return provenance transfers, CFG joins and loops,
block-parameter joins, role-mismatched calls, null method calls, and drop-call
signature mismatches.

**Drop thunk signature and contract.** The final slot stores a pointer to one
module-local drop thunk with signature:

```text
void drop_thunk(void* data)
```

The signature is a C-compatible, non-variadic call with one address-space-zero
pointer parameter and unit return. The thunk is a module function with
`FunctionLinkage::Internal` linkage; external linkage is rejected by the
module verifier and by the LLVM translator, which emits `InternalLinkage`. Its
safe ASCII symbol is outside the reserved `__zom_` domain (for example
`zom.drop.thunk.<ordinal>`) and its identity is independent of interface
names. Its body:

- invokes the concrete type's static drop glue on the pointed-to value: the
  maximal declared `deinit` only when that declared `deinit` is the verified
  authoritative cleanup recipe covering the whole aggregate storage and recipe,
  otherwise structured builtin cleanup in reverse canonical order, recursively
  including nested shape rules from this RFC; an unproved `deinit` may not
  suppress any descendant cleanup obligation;
- passes the data pointer as the receiver address when the declared
  destructor's first parameter is a reference to the owner type (matching the
  existing `lowerDrop` receiver rule), and otherwise calls the destructor with
  no receiver argument; for a zero-sized nested component or zero-sized erased
  payload the receiver is the mutability-correct aligned sentinel described
  under Zero-Sized Destructor Receiver Contract, never a parent aggregate
  address;
- does not free the payload storage and does not call any runtime drop or
  deallocation symbol;
- each drop-trivial concrete type identity has its own independent callable
  non-null internal no-op drop thunk, and a concrete type identity's own drop
  thunk may be reused only across multiple interface vtables or same-principal
  weakening views of that same concrete type identity; sharing or reusing any
  drop thunk (including a no-op thunk) across different concrete type
  identities is rejected by the LIR module verifier;
- assumes a non-null pointer for well-formed values; a zero-sized concrete type
  receives a non-null typed aligned sentinel as its data pointer.

**LogicalDropDynamicAction producer contract.**

1. **Ownership overlay.** In `overlay-drop-plan.cc`, add direct dynamic action
   discovery for a component whose `valueType` is `ExistentialTypeData`:
   - resolve Copy and Linear decisions through the existing marker proof
     queries; `discoverProjectionNode` records both decisions as
     `copyPositive` and `linearPositive` and classifies the component with the
     unified `ObligationClass` table. The checker proves a marker on an
     existential only when the existential's marker bounds or principal and
     additional interfaces require it (`requiredExistentialMarkers`); G4.2
     reads the resulting positive and negative decisions from the existing
     proof engine rather than adding a new marker rule;
   - if the static class is `None` (`Copy+ && Linear-`) and the verified
     erased concrete closure is recursively drop-trivial with zero
     `Linear`/resource obligations, emit nothing; if the concrete closure
     carries any cleanup action or `Linear` obligation, still emit one maximal
     root component `LogicalDropDynamicAction{existentialType=valueType}` to
     discharge that concrete obligation even though the static interface view
     is `Copy+ && Linear-`;
   - otherwise (`LogicalOnly`, `LinearAndLogical`, and `LinearOnly`, including
     `Copy+ && Linear+`) emit one maximal root component with
     `LogicalDropDynamicAction{existentialType=valueType}` and no descendant
     components;
   - require that the existential has a single principal and no additional
     interfaces for the G4.2 admitted slice. If the type is an open generic,
     multi-behavior, or otherwise unresolvable existential, fail closed rather
     than emitting an action that cannot be lowered;
   - `validDropAction` in `ownership-event-overlay.cc` must verify
     `existentialType == componentType` and that the component type is
     `ExistentialTypeData`; it rejects `LogicalDropDynamicAction` only on an
     owned existential component whose static class is `None` and whose
     verified concrete closure is recursively drop-trivial with zero
     `Linear`/resource obligations, and on non-existential component types
     such as a reference, raw pointer, union, nominal, or primitive. A static
     `None` existential over a concrete closure carrying cleanup or `Linear`
     obligation requires the dynamic action. The overlay validation uses the
     same `ObligationClass` table plus verified concrete closure: `LinearOnly`
     accepts a dynamic action on an owned existential; declared and builtin
     actions are rejected on `Copy+`; and an action-free component is valid for
     a structural `None` root and a structural `LinearOnly` root, each of which
     emits no root-level direct action of its own while retaining every child,
     aggregate, and error-union active-branch obligation to be discharged by
     its own component action, for an action-free non-`Copy` leaf or other
     action-free structural cases above, and for an owned existential only when
     its static class is `None` and its verified concrete closure is
     recursively drop-trivial with zero `Linear` obligation. An action-free
     component is invalid whenever it omits a retained descendant or
     error-union active-branch obligation, omits a required concrete
     existential obligation, or leaves an undischarged `Linear` obligation;
     the producer, validator, and resource requirement must agree on this
     distinction. The recorded
     implemented baseline `8b9b167c` rejects any action on a Copy-positive
     component; G4.2 replaces that predicate everywhere with the unified
     classifier plus concrete closure so the producer, validator, and resource
     requirement agree.
   - The verified cast resource plan must preserve dynamic dispatch evidence
     and the underlying obligation through the cast-specific proof:
     `DynErase` requires the exact selected `InterfaceInstantiation` (full
     closed instance), implementation, and witness proof per RFC 0007 and maps
     the concrete source action and ownership generation to the resulting
     dynamic action without creating a second resource; `DynUpcast` carries
     the source and target closed `InterfaceInstanceId` path and preserves the
     embedded payload, obligation generation, concrete recipe, the concrete
     type's own callable non-null drop thunk slot (a callable non-null no-op
     drop thunk for a drop-trivial concrete type; reusable only across multiple
     interface vtables or same-principal weakening views of that same concrete
     type identity, never across different concrete type identities), and
     concrete bitmap; its static-view-driven
     logical drop action follows the destination static class and concrete
     closure and may change under legal weakening (for example same-principal
     Copy weakening `None` to `LogicalOnly` emits `LogicalDropDynamicAction`
     through the reused callable non-null no-op drop thunk slot); a null or
     sentinel drop slot is rejected, and sharing or reusing any drop thunk
     (including a no-op thunk) across different concrete type identities is
     rejected by the LIR module verifier.
     `Identity`, `UnionInject`, and `CheckedPayload` use their cast-specific
     preservation proof in `preservesUnderlyingObligation`. The source and
     destination static views may differ only through the closed legal
     static-weakening transfer table in the unified classification section;
     the underlying concrete obligation and generation must be preserved. A
     cast route whose static change falls outside that table, enhances a
     marker beyond the concrete proof, drops an undischarged `Linear`
     obligation, or contradicts that evidence is invalid before ownership
     analysis.
2. **Verified executable MIR.** `drop-elaborated-mir.cc` already marks
   `nativeDrop` when a discharge component carries an action. Extend the
   discharge fixtures and verifiers so a concrete dynamic obligation already
   present is preserved through logical drops, overwrite drops, return
   transfers, consuming-call transfers, and cast digest routes, while a
   static-view-driven logical drop action follows the destination static class
   and concrete closure per the closed static-weakening table. A return or
   consuming call transfers the dynamic obligation rather than dropping it;
   normal exits execute it. Every stage
   verifies the class of the component against the unified `ObligationClass`
   table, covering all four Copy/Linear combinations through executable MIR,
   and checks that every nested dynamic component maps to exactly one native
   dynamic discharge with no zero-discharge or duplicate parent-discharge path.
3. **Native action adapter.** Extend `lir::NativeDropTarget` in
   `compiler/lir/mir-to-lir.h` with `NativeDynamicDrop{existentialType}`.
   `nativeDropActions` in `tools/zomc/zomc-native.cc` maps
   `LogicalDropDynamicAction` to this target instead of returning failure.
   The existing failure for any unknown action remains. Mirror the branch in
   the test helper in `tests/unittests/compiler/lir/mir-to-lir-test.cc`.
4. **LIR validation and lowering.** `ModuleLowerer::resolveDrops` validates
   that a `NativeDynamicDrop` target matches the drop place's result type, is
   an `ExistentialTypeData` with a single-principal closed hierarchy, and has
   a layout keyed by the full closed `InterfaceInstanceId` (interface
   definition plus canonical type arguments) with checked total slot count
   `M + A + 1`. `lir-drop-lowerer.cc` lowers a dynamic drop as:
   - apply the existing `Open` drop-flag condition and enum/variant guards;
   - address the existential place, which carries `FatPointer{interfaceId}`
     provenance for the full closed principal instance; extract field zero
     (`data`) and field one (`vtable`) using the existing carrier layout;
     field one produces `VtablePointer{interfaceId}` provenance from the
     `FatPointer{interfaceId}` value, while the aggregate itself is never used
     as a vtable base;
   - load the drop slot pointer from the vtable with `VtableSlotLoad` whose
     payload carries the full `InterfaceInstanceId` (the existential's single
     closed principal instance), `role = VtableSlotRole::Drop`, and
     `slotIndex = M + A`; no total count is embedded in the statement;
   - clear the place's drop flags before the call (matching declared and
     builtin drop behavior);
   - emit an indirect call with the data pointer as the single argument and
     unit result, continuing on the normal continuation block; the verifier
     checks the `Drop` callee signature as `unit(pointer(0))` and role-safe
     callee provenance;
   - fail lowering with `InvalidMir`/`UnsupportedFeature` if the place is not
     an owned existential carrier or the typed provenance and vtable slot
     contract cannot be proven, and ensure any nested dynamic component is
     lowered exactly once.
5. **LLVM and executable inspection.** Extend `lir::Vtable` with the fields,
   full-instance `InterfaceVtableLayout` module table, authenticated
   `MarkerBitmapProof` metadata, and typed ABI provenance defined above, and
   emit `VtableSlotLoad` full-instance/role/index data for all method,
   ancestor, and drop slot loads. `llvm-translator.cc` emits each vtable as
   the target-layout struct `{ i64 size, i64 align, i64 marker_bitmap, [M + A
   + 1 x ptr] }`; opaque incomplete tables emit `ptr null` placeholders from
   `kNullVtableFunctionIndex` in the `0..M-1` method range, real ancestor
   pointers in the `M..M+A-1` range, and the drop pointer at `M+A`.
   `VtableAddr` yields the address of field 3 slot 0 (the post-prefix
   slot-zero pointer, `base + 24` on 64-bit targets); `VtableSlotLoad` is a
   constant-index load from `vtablePointer + slotIndex * ptr_size`, verified
   against the module layout's `M`, `A`, and `M + A + 1` total. Before
   emitting any vtable global, the translator rechecks the authenticated
   `MarkerBitmapProof` concrete identity, requester, proof snapshot, target
   layout identity, reserved bits, and concrete size/alignment against the
   LLVM module data layout and fails closed on mismatch. Drop thunks are
   emitted as internal-linkage LLVM functions and validated to have the
   `void(ptr)` signature and internal linkage. Because vtables and thunks are
   module-local, no new runtime symbol and no inspector hardcoding is
   introduced: `makeHostedExecutableLinkRequest` still projects only LLVM
   reported runtime symbols plus `__zom_runtime_exit`, and
   `ExecutableImageInspector` still requires executable, file-backed
   definitions of exactly those symbols and rejects eligible unresolved
   runtime references.

**Payload storage safety invariant and verified erasure evidence.** A shared
module-owned constant used for concrete erasure is not owned by each `dyn`
value. An owned `dyn` value whose concrete type has a non-trivial drop action
must point at a distinct per-generation payload slot for the lifetime of its
ownership obligation. `ModuleLowerer::allowsConstantData` at the recorded
implemented baseline `8b9b167c` iterates only `vtable.functionIndices()` and
checks each callable body's first local is a `Parameter` whose type is a
`ReferenceTypeData` with `Mutability::Const`; it returns vacuously true when
`functionIndices` is empty. G4.2 combines that const-receiver method check with
a recursive drop-triviality check over the concrete type and never treats an
empty `functionIndices` or a table with null opaque placeholders as sufficient
by itself. Shared constant data is admitted only when the erased expression is
compile-time materializable as an immutable constant aggregate, the concrete
type is recursively drop-trivial with zero Linear/resource obligations, the
union of the concrete `deinit` receiver and every dynamic method receiver of
the target interface and all reachable ancestor interfaces requires no
writable receiver (every receiver use is a shared `&` reference), and
`allowsConstantData` passes; a runtime-computed drop-trivial value never enters
`SharedConstant`.

Drop-triviality is a recursive verified predicate over the concrete type: a
type is drop-trivial only when it has no declared `deinit` anywhere in its
stored structure and every stored component (nominal field, object field,
tuple element, fixed-array element, union/error-union alternative, and nested
component) recursively satisfies the same predicate. The closure additionally
excludes every component that carries an ownership obligation even without a
declared `deinit`: any nested `dyn`/existential storage (which itself carries
a dynamic drop action unless the whole existential is `Copy+ && Linear-`, and
`Copy+ && Linear-` existential storage still contains a vtable/provenance
pair that is not a compile-time constant aggregate), and any `Linear`
obligation or `Linear+` component. In other words, drop-trivial means the
complete recursive closure has zero cleanup actions and zero Linear/resource
obligations. A zero-sized component with a declared `deinit` or a nested
cleanup obligation is not drop-trivial.
The predicate is evaluated from verified MIR/ownership data for the concrete
semantic type, not guessed from a unit carrier or an empty vtable method list.
The dataflow classifies every erasure concrete type as drop-trivial or
non-trivial, including concrete types whose source value is a local temporary;
drop-triviality alone does not select `SharedConstant`—the value must also be
materializable as a compile-time immutable constant, as defined below.

**Ownership place and payload slot are distinct.** The ownership place is the
MIR local/place that holds the owned `dyn` fat pointer (`{data, vtable}`) and
carries the drop flag and Linear obligation. The payload slot is the separate
storage object that contains the erased concrete value; it has its own
identity, address, alignment, mutability, and live interval and is not the
ownership place, its fat-pointer slot, or a shared module constant for a
non-trivial value. One ownership place may be initialized repeatedly: each
initialization event, root place, and type creates a new ownership generation
keyed by the MIR initialization event and root place. An `ErasureSiteFact`
therefore identifies `erasureEvent`, `CoercionSite`, source and existential
types, `ownershipGeneration`, `payloadSlotId`, storage class, concrete
identity, drop-triviality result, storage owner/scope, live interval, proof
snapshot identity, and either the accepted storage proof or a typed rejection
reason.

**Per-generation lifetime and transfer.** Ownership/MIR dataflow proves the
payload-slot lifetime per ownership generation, not per syntactic place or
function-wide return shape:

- A new erasure generation records its storage class and, for a
  `LocalTemporarySlot` generation, the fresh payload slot and its live interval
  from the erasure event to the generation's consuming event (normal drop,
  overwrite, return, or consuming call). The slot remains live until that
  event; dropping, overwriting, or freeing earlier fails closed. A
  `SharedConstant` generation allocates no local payload slot: its fact
  records the module-owned constant datum pointer and the admitted
  preconditions, and it becomes a `LocalTemporarySlot` generation whenever the
  value or precondition no longer qualifies.
- A move of the owned `dyn` fat pointer transfers the generation and, for a
  `LocalTemporarySlot` generation, its payload slot to the destination
  ownership place. The source generation is dead and must not be used or
  dropped again; a payload slot remains the same live storage, and its
  lifetime extends through the destination place's interval. A same-scope
  computed local `AssignmentRhs` that moves the fat pointer into a local
  destination continues the same generation and payload slot; this is the
  retained safe computed-local case. An assignment, aggregate store, capture,
  return, argument transfer, or escaping assignment that cannot prove the
  storage covers the destination generation's full lifetime is `Rejected`.
- A reborrow `&dyn`/`&mut dyn` is a non-owning alias with no ownership
  generation and no storage obligation; it cannot extend the payload slot's
  lifetime. Copying an owned `dyn` with non-trivial drop is rejected because it
  would duplicate the ownership generation and drop obligation; only
  compile-time constant, recursively drop-trivial data whose `SharedConstant`
  preconditions hold may be copied.
- At a CFG join, an ownership generation is accepted only when all reachable
  incoming edges carry the same generation and storage-class identity with a
  live interval covering the join and all subsequent uses; different slots,
  dead generations, missing facts, or ambiguous owners fail closed. A
  destination overwrite ends the old generation and creates a new generation
  for the replacement value; a `LocalTemporarySlot` replacement binds a new
  payload slot and retires the old slot at the overwrite, while a
  `SharedConstant` replacement has no local slot and must satisfy both
  preconditions again (a runtime-computed replacement such as `Second { tag }`
  therefore creates a `LocalTemporarySlot` generation).

Erasure storage is classified explicitly as `SharedConstant`,
`LocalTemporarySlot`, or fail closed (`Rejected`); `lir` lowering must consume
that verified classification and must not decide from the function-wide
`escapingErasure = module.returnsExistential(resultType)` flag in
`lir-function-lowerer.cc`. The checker records the `CoercionSite` on each
checked coercion fact; HIR/MIR lowering preserves the exact erasure event,
source type, and target existential; ownership and MIR dataflow attach the
verified `ErasureSiteFact` for each generation. The `ExecutableMirVerifier`
checks that every fact matches the MIR event, place, type, generation,
storage class, payload slot, revision, and coercion route. Per generation it
verifies either exactly one live payload slot for a `LocalTemporarySlot`
generation or, for a `SharedConstant` generation, that no local payload slot is
allocated and the data pointer names the admitted module-owned constant datum;
a `SharedConstant` fact naming a payload slot or a `LocalTemporarySlot` fact
lacking one fails verification.

**First rejection stage with verified evidence.** Rejection happens at the
first stage that has the evidence required to decide, and later stages never
re-decide:

- **HIR stage.** `HirBuildContext::supportsNativeDynErase` / `collectDyn*`
  rejects source-level coercion sites or shapes that are unsupported before
  MIR construction (`ConditionalThen`, `ConditionalElse`,
  `ExplicitDynAnnotation`, unsupported multi-behavior/open generic erasures,
  and non-place or otherwise unlowerable forms), with the typed diagnostic
  reason and `CoercionSite`. HIR does not guess storage lifetime; it records
  the erasure event and site for MIR ownership analysis.
- **Ownership/MIR verification stage.** The verified ownership/MIR dataflow is
  the first stage with move, alias, generation, and lifetime evidence. It
  classifies every erasure as `SharedConstant`, `LocalTemporarySlot`, or
  `Rejected` and, for a rejection, records the typed
  `ErasureRejectionFact` (reason, site, source/target type, generation,
  required-versus-actual live interval, proof snapshot) in verified MIR. A
  missing, mismatched, or inconsistent fact is a verification failure; a
  policy rejection such as escaping `Return`, `Argument`, escaping
  `AssignmentRhs`, `AggregateField`, escaping `AnnotatedInitializer`, or
  ambiguous/overlapping generations is an explicit `Rejected` fact.
- **LIR stage backstop.** `zomc-native` and
  `lir-fat-pointers.cc::eraseConcrete` receive the verified `ErasureSiteFact`
  explicitly and validate it by storage class rather than requiring a payload
  slot unconditionally: for `SharedConstant`, they verify that no payload slot
  is allocated and that the data pointer names the admitted module-owned
  constant datum under both preconditions and the read-only receiver union; for
  `LocalTemporarySlot`, they verify the dedicated payload-slot identity,
  lifetime, alignment, and writability. A fact whose storage class disagrees
  with its slot evidence, such as a `SharedConstant` fact carrying a payload
  slot or a `LocalTemporarySlot` fact lacking one, is a verification failure. A
  missing, mismatched, or `Rejected` fact is an internal
  `InvalidMir`/`UnsupportedFeature` backstop for malformed input, not a second
  source rejection decision. `eraseConcrete` must not reconstruct the decision
  from a function-wide return check, must not require a payload slot for
  `SharedConstant`, and must not allocate an unverified payload slot.

The storage and site rules are:

- **SharedConstant.** Module-owned shared constant data requires **both**
  independent preconditions, evaluated separately and evidenced in the
  `ErasureSiteFact`, plus a read-only receiver union:
  1. **Compile-time materializability.** The erased expression itself must be
     materializable as a compile-time immutable constant datum: it is a
     literal/constant aggregate lowered through `Module::constant` to an
     `AggregateConstant`, or a constructor tree traced by
     `soleConstantConstruction`/`constantConstruction` with no runtime operand,
     and `ModuleLowerer::allowsConstantData` accepts the vtable's const
     receiver shape. A value containing a runtime-computed field (for example
     `Second { tag: tag }` where `tag` is a function parameter) is not
     materializable as a global constant even when its type is drop-trivial;
     the baseline `lir-fat-pointers.cc:876-915` already takes the local-slot
     branch for such values when `escapingErasure` is false.
  2. **Recursive zero-obligation closure.** The recursive drop-triviality
     predicate above passes: no declared `deinit`, no nested
     `dyn`/existential, and no `Linear`/resource obligation anywhere in the
     concrete closure.
  In addition, the receiver union of the concrete `deinit` receiver (if
  declared) and every dynamic method receiver of the target interface and all
  reachable ancestor interfaces must require no writable receiver; if any
  receiver is a mutable reference `&mut T`, `SharedConstant` is forbidden and
  the erasure must not use a read-only `GlobalData` or shared constant.
  Only when both preconditions and the read-only receiver union hold may the
  erasure use module-owned shared constant data with no local payload slot. A
  drop-trivial concrete value with no methods or opaque method placeholders is
  admitted; a non-trivial concrete value is never admitted, even when method
  placeholders are empty. A drop-trivial but runtime-computed value is
  classified `LocalTemporarySlot`, not `SharedConstant`, and keeps a proven-safe
  local slot.
- **Runtime-computed drop-trivial replacement generations.** A baseline
  positive shape such as `tests/unittests/compiler/lir/dyn-mutable-return-ir-test.cc:370-388`
  (`mut drawn: dyn Drawable = First { tag: 13 }; drawn = Second { tag: tag };`
  with a runtime parameter) must keep lowering through a local payload slot:
  the initial literal may use a constant or a slot, while the computed
  `Second { tag }` replacement is never classified `SharedConstant` and must
  keep a dedicated local payload slot, write a fresh local payload value, and
  take its address for the `data` word. On every concrete-value replacement the
  verifier requires the old ownership generation to retire (its slot's live
  interval ends at the overwrite), the new `LocalTemporarySlot` generation to
  be allocated and bound to a payload slot, and the fat pointer's `{data,
  vtable}` pair to be re-initialized coherently for the new concrete type;
  reusing one slot across generations is allowed only when the verifier proves
  the old generation is dead and the new pair is fully written before any
  load. This preserves the existing native entry positive case and its
  `initializations == 1`, `overwrites == 1`, and dispatch-count assertions.
- **LocalTemporarySlot.** A non-trivial concrete value is admitted only when
  the erasure event is verified to allocate a fresh function-local payload slot
  that is distinct from the ownership place, aligned as required, writable
  whenever any receiver in the receiver union is `&mut T`, and whose lifetime
  covers the ownership generation. `AnnotatedInitializer` is admitted for a
  non-escaping local binding initializer; the safe computed local
  `AssignmentRhs` move is admitted when it preserves the same generation and
  slot through a same-scope owning local destination. `Return`, `Argument`,
  escaping `AssignmentRhs`, `AggregateField`, and escaping
  `AnnotatedInitializer` are `Rejected` for non-trivial concrete values and use
  `SharedConstant` only when both the compile-time materializability and the
  recursive zero-obligation conditions and the read-only receiver union hold; a
  runtime-computed drop-trivial value stays on its verified local slot. The
  remaining coercion sites (`ConditionalThen`, `ConditionalElse`,
  `ExplicitDynAnnotation`) remain HIR rejected. Cross-scope or heap-boxed owned
  `dyn` values with non-trivial drop glue are a separate non-blocking follow-up
  RFC; G4.2 does not admit them.

The four escaping site classes (`Return`, `Argument`, `AssignmentRhs`, and
`AggregateField`) each require positive drop-trivial and negative non-trivial
test coverage, in addition to positive non-escaping `AnnotatedInitializer`,
safe computed-local `AssignmentRhs`, per-generation move/reassignment/alias
lifetime transitions, drop-trivial local classification, first-stage rejection
evidence assertions, and negative escaping `AnnotatedInitializer` coverage.
The erasure tests must also include a positive slotless `SharedConstant` path
proving that no local payload slot is allocated and the data pointer names the
module constant, and a negative proving that a runtime-computed
drop-trivial value such as `Second { tag }` is never classified
`SharedConstant` and keeps a dedicated `LocalTemporarySlot` generation with
per-generation rebinding and old-slot retirement.

### Runtime Drop ABI And `__zom_drop` Disposition

The recorded implemented baseline source facts at `8b9b167c` are:

- `runtime/drop.h` declares `void __zom_drop(void* value);` and `runtime/drop.c`
  is an empty `(void)value;` no-op.
- `runtime/CMakeLists.txt` includes `drop.c` in the static `runtime` archive;
  `tests/unittests/runtime/CMakeLists.txt` includes it in the coverage archive
  and builds `drop-test`, and `tests/unittests/runtime/runtime-c-abi.c` calls
  `__zom_drop` directly.
- No production compiler path emits a call to `__zom_drop`. Declared
  destructors lower through `ModuleLowerer::callable` to module functions, and
  builtin drops expand structurally in `lir-drop-lowerer.cc`; `lir-verifier.cc`
  nevertheless reserves `__zom_drop` in the closed ten-symbol runtime set and
  pins its signature to `unit(pointer(0))`.
- `scripts/check-coverage-lcov.py` lists `runtime/drop.c` in the required
  unittests source set, and the design notes
  `docs/design/ir/runtime-allocator-abi.md`, `docs/design/ir/lir.md`, and
  `docs/design/ir/task-runtime-abi.md` describe the symbol as a trivial drop
  entry. `ExecutableImageInspector` does not hardcode it.

**Primary proposal (G4.3 closure): remove the dead symbol.** After G4.1 and
G4.2 land, delete `runtime/drop.h` and `runtime/drop.c`, remove `drop.c` from
the runtime archive and runtime test archive, remove the `drop-test` target,
remove direct `__zom_drop` use from `runtime-c-abi.c`, and replace the
runtime drop tests with compiler-side structured and vtable drop tests.
Remove `__zom_drop` from the closed runtime symbol set and utility signature
check in `lir-verifier.cc`, remove `runtime/drop.c` from
`scripts/check-coverage-lcov.py`, and update the three design notes in the same
G4.3 change. The G4.3 change must also update RFC 0068 during G4.3—not at a
later reconciliation—to remove `__zom_drop` from its closed ten-symbol runtime
list and from any test-plan or acceptance wording that still describes it as
live. Also update the stale planning references in
`docs/plan/2026-q4.md` (actual matches at lines 401-402, 1632, 1651, 1683,
1686, and 1691) and `docs/design/remaining-work-task-list.md:290` so they no
longer describe `__zom_drop` as a live runtime entry or an expected lowering
call. Keep `runtime/alloc.{h,c}` and its four `__zom_heap_*` entries
unchanged. Keep `ExecutableImageInspector` free of any drop symbol name:
normal-path cleanup is static module-local glue or a module-local vtable
thunk, and no generated module references a runtime drop entry. No
replacement `__zom_*` symbol is added.

Preserve the verifier's negative regression instead of deleting it. At
`tests/unittests/compiler/lir/lir-verifier-test.cc:1184`, the positive
declaration acceptance case for `__zom_drop` becomes a negative assertion that
the declaration fails with `ExternSymbolNotInRuntimeDomain`; at
`tests/unittests/compiler/lir/lir-verifier-test.cc:1241`, the malformed
`__zom_drop` declaration negative test remains present and asserts the same
outside-domain fault rather than being removed or weakened to a different
symbol. **The unique required fixture spelling is non-contiguous** for both
negative fixtures: construct the removed symbol name from non-contiguous
pieces, for example `zc::str("__zom_", "drop")` or split adjacent string
literals, so no test source line contains the contiguous exact symbol and no
test-record exemption is needed or permitted. Retaining a contiguous literal
spelling in either fixture is a G4.3 acceptance failure; there is no parallel
literal-exemption track. Add a negative runtime
archive/coverage check that `drop-test` and `drop.c` are absent and that no
executable inspection profile requires the symbol.

G4.3 acceptance uses exact-symbol matching, not a substring scan. The
acceptance predicate is the identifier-boundary regular expression
`(^|[^A-Za-z0-9_])__zom_drop([^A-Za-z0-9_]|$)`: it matches the standalone
runtime symbol and does not match longer identifiers such as
`__zom_drop_owned_panic_info`, `__zom_drop_glue`, or `my__zom_drop`. Because
matching is exact, `__zom_drop_owned_panic_info` is an external identifier
outside the exact scan predicate, not an exemption entry, and stays valid in RFC 0006 and RFC 0016. Run the check
with `git grep -n -E '(^|[^A-Za-z0-9_])__zom_drop([^A-Za-z0-9_]|$)' -- .`
using only these precise historical-record exemptions:

- `docs/rfc/tracking/0007-review-and-implementation.md`
- `docs/rfc/tracking/0049-enum-variants-and-exhaustive-matching-review.md`
- `docs/rfc/tracking/0063-channels-select-synchronized-memory-model-review.md`
- `docs/rfc/tracking/0064-async-await-work-stealing-scheduler-cancellation-review.md`
- `docs/rfc/tracking/0069-all-shape-non-unwind-drop-glue-and-runtime-abi-review.md`
- `docs/rfc/0069-all-shape-non-unwind-drop-glue-and-runtime-abi.md`

No other file may retain a contiguous `__zom_drop` spelling in live source,
tests, scripts, design notes, planning documents, or RFC 0068 after G4.3. The
formal RFC 0069 proposal and its tracker are exempt only as historical design
and review records describing the removal disposition; `docs/rfc/0068-*` is
not exempt and must be updated in the G4.3 change. The two intended negative
`lir-verifier-test.cc` fixtures are not grep exemptions: they must use the
mandatory non-contiguous construction above, so they produce zero exact-symbol
matches and the allowlist contains only the historical documents listed.

**Alternative dispositions rejected:**

- **Keep `__zom_drop` as the universal runtime drop entry.** A single
  `void(void*)` call cannot know a value's type, layout, active variant, or
  concrete vtable dispatch. Routing builtin drops to it would either remain a
  silent no-op or require a runtime type descriptor and a second dispatch
  mechanism duplicating compiler-known structure. It also adds a runtime call
  to every trivial cleanup.
- **Keep `__zom_drop` until G3 unwind lands.** G4 normal-path cleanup is
  decoupled from unwind by design. Carrying a dead symbol through G4 keeps a
  false runtime contract, an extra closed-set entry, and stale runtime tests
  and documentation; G3 landing pads will reuse the same structured glue and
  drop thunk actions, not a no-op entry.
- **Replace `__zom_drop` with a new runtime `__zom_drop_glue` or deallocation
  symbol now.** Static glue and vtable thunks need no runtime helper. Adding a
  new symbol without a concrete runtime consumer violates the closed-domain
  and remove-unused-surface rules; any future FFI or cross-module drop need
  requires its own contract change.
- **Remove it from LIR but leave the archive object.** Rejected because the
  runtime archive would still export a symbol the compiler rejects and tests
  call, leaving a dead ABI artifact with stale coverage requirements.

### Phasing And Dependencies

| Phase | Scope | Exit condition |
|---|---|---|
| G4.0 | This RFC proposal | Normal-path contract, shape table, vtable/thunk layout, dynamic action chain, `__zom_drop` disposition, and verification plan are frozen in a REVIEW RFC. |
| G4.1 | Object and union/error-union closure | Marker proof, `hasDropComponent`, `scopedDropTypes`, drop-plan positional projection, overlay and built-MIR validation, qualified optional-object HIR rejection, and tag-guarded LIR expansion agree for `ObjectTypeData` (reverse canonical field-vector order) and uniquely-roled tagged `UnionTypeData`; untagged, missing-role, or multi-role unions fail closed; zero-sized sentinel receivers are covered; regression tests cover reverse canonical order, maximal `deinit`, inactive payloads, and missing tagged layout. |
| G4.2 | Dynamic dispatch | `LogicalDropDynamicAction` is produced and verified through MIR/native adapter/LIR/LLVM under the unified `ObligationClass` table; `InterfaceVtableLayout`, provenance-verified slot loads, vtable prefix and drop slot layout, internal thunks, proof-snapshot bitmap validation, and typed zero-sized sentinels are emitted; `&dyn` non-owning behavior is pinned; escaping owned `dyn` non-trivial erasure fails closed with verified `ErasureSiteFact` evidence. |
| G4.3 | Runtime drop ABI closure | `__zom_drop` is removed from the archive, LIR closed set, RFC 0068, tests, coverage requirements, and docs; the `lir-verifier-test` negative regression is preserved; exact-symbol `git grep` passes with precise historical exemptions; structured glue and vtable thunks are the sole normal-path mechanism. |
| G3 follow-up | Unwind landing pads | RFC 0046/G3 reuses the G4 drop actions and glue on unwind edges; no parallel cleanup semantics. |

Dependencies and blockers:

- `SliceTypeData` is non-owning and has no drop; no implementation is pending.
- `DynamicArrayTypeData` is owned, but its value representation and codegen are
  blocked on remaining F3 work. It stays fail-closed in carrier creation,
  `containsFatPointer`, and drop lowering until F3.
- Generic instantiation, generic type substitution instances, and open generic
  `dyn` types are blocked on E1. Generic definitions are skipped or rejected
  before drop lowering; no generic drop plan is instantiated before
  monomorphization provides concrete types.
- Source `new`/`delete` lowering is a separate complete RFC and does not block
  G4 because no source heap ownership exists yet.
- Unwind landing pads are G3 and RFC 0046; G4 does not change unwind targets
  or add landing-pad blocks.

### Interfaces With G2 And G3

```mermaid
flowchart LR
    A["Ownership overlay + drop plan"] --> B["DropElaboratedMir discharges"]
    B --> C["zomc-native NativeDropAction"]
    C --> D["LIR resolveDrops + drop lowering"]
    D --> E["LLVM static drop glue / vtable thunks"]
    G2["G2 Linear guards (RFC 0063) + async frame drop (RFC 0064)"] --> A
    G3["G3 unwind landing pads (RFC 0046)"] --> B
    D --> G3
```

- **G2 / RFC 0063 Linear guards.** `Mutex`/`RwLock` guards are `Linear`
  values that release in scope-exit drop glue and have no public unlock. The
  G4 drop plan and structured/declared glue provide the exactly-once
  normal-path action for guard types; `LogicalDropDeclaredAction` covers a
  guard type's declared `deinit`, and `Linear` obligations are linked through
  the existing `DropPlanMode::Closed/Open` and `ZOM4063-ZOM4066` checks. G4
  does not change the guard API or marker rules; it supplies the shape
  completeness the guard slice is gated on.
- **G2 / RFC 0064 async frame drop.** Generated async frames are frame structs
  holding frame-resident values; cancellation and scope exit must destroy the
  frame through RFC 0007 drop glue. G4 supplies complete normal-path shape
  coverage (including objects, error unions, and owned existentials) so the
  frame drop glue can lower a generated struct without silent omissions. Heap
  frame storage is an RFC 0063 allocator concern; G4 does not allocate or free
  frame storage and does not require `__zom_drop`.
- **G3 / unwind landing pads (RFC 0046).** G4 cleanup is normal-path only.
  Under the current abort-only panic contract, panic performs no cleanup. When
  G3 introduces unwind landing pads, each landing pad must invoke the same G4
  logical drop actions: declared `deinit` as the maximal action only under the
  authoritative whole-aggregate coverage proof, structured builtin descent,
  and vtable `drop_in_place` thunks for owned existentials.
  G3 must not define a second cleanup semantics. G4's verifiers keep unwind
  edges out of the admitted flow subset until G3 extends them.

## Repository Impact

| Area | Paths | Owner |
|---|---|---|
| Marker proof, drop-component discovery, structural container facts, union marker subject and step, semantic type carriers | `compiler/checker/body/marker-proof.{h,cc}`, `compiler/checker/facts/signature-facts.{h,cc}`, `compiler/checker/facts/signature-fact-records.cc`, `compiler/checker/facts/signature-impl-source.cc`, `compiler/checker/inference/checked-facts-codec.cc`, `compiler/checker/core/marker-authority.{h,cc}`, `compiler/type/core-distribution.{h,cc}`, `compiler/type/semantic-type-data.h`, `docs/spec/chapters/03-types.md` | `binder-checker` |
| Drop plan, overlay projection validation, executable MIR discharges, dynamic action, runtime archive | `compiler/ownership/overlay/overlay-drop-plan.cc`, `compiler/ownership/overlay/overlay-project.cc`, `compiler/ownership/overlay/ownership-event-overlay.{h,cc}`, `compiler/ownership/overlay/drop-elaborated-mir.{h,cc}`, `compiler/ownership/facts/init.cc`, `compiler/ownership/facts/resources.{h,cc}`, `runtime/drop.{h,c}`, `runtime/CMakeLists.txt`, `docs/spec/chapters/14-memory-management.md` | `runtime-memory` |
| Error-union tagged payload semantics and panic/abort boundary documentation | `docs/spec/chapters/11-error-handling.md`, `compiler/diagnostics/**` | `error-system` |
| HIR destructor-scope discovery, optional-object HIR rejection, built-MIR projection validation, native action adapter, LIR drop lowering, error-union role lowering and extraction, vtable layout, constant erasure, LLVM emission, runtime symbol verification | `compiler/hir/hir-internal.{h,cc}`, `compiler/hir/build/collect-callable-header.cc`, `compiler/hir/build/recursive-hir-builder.cc`, `compiler/hir/build/recursive-hir-destructors.cc`, `compiler/hir/build/hir-builder.cc`, `compiler/mir/built-mir.cc`, `compiler/mir/build/recursive-mir-places.cc`, `tools/zomc/zomc-native.cc`, `compiler/lir/lir-drop-lowerer.cc`, `compiler/lir/lir-module-lowerer.cc`, `compiler/lir/lir-module.{h,cc}`, `compiler/lir/lir-error-lowering.cc`, `compiler/lir/lir-legalization.cc`, `compiler/lir/lir-function-lowerer.cc`, `compiler/lir/lir-function-lowerer-internal.h`, `compiler/lir/lir-fat-pointers.cc`, `compiler/lir/mir-to-lir.h`, `compiler/lir/mir-to-lir-internal.h`, `compiler/lir/verify/lir-verifier.{h,cc}`, `compiler/backend/llvm/llvm-translator.cc` | `ir-backend` |
| G2 Linear guard and async frame drop interface contracts | `runtime/task/**`, `docs/spec/chapters/15-concurrency.md` | `concurrency` |
| Design notes and task-list alignment | `docs/design/ir/runtime-allocator-abi.md`, `docs/design/ir/lir.md`, `docs/design/ir/task-runtime-abi.md`, `docs/design/remaining-work-task-list.md`, `docs/plan/2026-q4.md` | `spec-audit` |
| Unit tests, LLVM tests, runtime C ABI test, coverage gates, CI workflow | `tests/unittests/compiler/checker/body/marker-proof-test.cc`, `tests/unittests/compiler/checker/facts/signature-facts-test.cc`, `tests/unittests/compiler/checker/facts/signature-facts-codec-test.cc`, `tests/unittests/compiler/checker/inference/checked-facts-test.cc`, `tests/unittests/compiler/type/core-distribution-test.cc`, `tests/unittests/compiler/mir/built-mir-test.cc`, `tests/unittests/compiler/ownership/overlay/ownership-event-overlay-test.cc`, `tests/unittests/compiler/ownership/overlay/ownership-drop-elaboration-test.cc`, `tests/unittests/compiler/ownership/facts/ownership-capture-test.cc`, `tests/unittests/compiler/ownership/facts/ownership-linear-source-test.cc`, `tests/unittests/compiler/lir/mir-to-lir-test.cc`, `tests/unittests/compiler/lir/lir-module-test.cc`, `tests/unittests/compiler/lir/lir-fat-pointers-test.cc`, `tests/unittests/compiler/lir/lir-verifier-test.cc`, `tests/unittests/compiler/lir/lir-legalization-test.cc`, `tests/unittests/compiler/lir/dyn-upcast-ir-test.cc`, `tests/unittests/compiler/lir/extended-dyn-lir-test.cc`, `tests/unittests/compiler/backend/llvm-translation-test.cc`, `tests/unittests/compiler/backend/llvm-super-vtable-test.cc`, `tests/unittests/compiler/backend/llvm-fat-pointer-test.cc`, `tests/conformance/expectations/hir/11-error/error_union_construct_pos_15.check`, `tests/conformance/expectations/hir/11-error/error_unwrap_lowering_pos_18.check`, `tests/unittests/runtime/drop-test.cc`, `tests/unittests/runtime/runtime-c-abi.c`, `tests/unittests/runtime/CMakeLists.txt`, `scripts/check-coverage-lcov.py`, `scripts/check-ownership-coverage.py`, `.github/workflows/CI.yml` | `verification` |

## Security And Safety Impact

Drop glue is memory safety critical. This RFC requires:

- Active-tag and active-variant guards before addressing a payload. Inactive
  storage is never read or dropped. A malformed runtime tag skips payload
  cleanup rather than reading an inactive slot.
- Non-owning values (`&T`, `&mut T`, raw pointers, function pointers, slices,
  and `&dyn`/`&mut dyn`) never destroy referents or elements. This prevents
  double-free and use-after-free from borrowing.
- Drop flags are cleared before cleanup and never cross a reference
  dereference; overwrite staging completes the replacement value before
  cleanup so an alias cannot observe a half-written value.
- A missing shape branch fails closed. The existing `expandBuiltin` final
  `else if` rejects every remaining root type and every remaining non-root
  non-leaf type, allowing only non-root leaves to fall through; closing
  object and union discovery in `hasDropComponent`,
  `storedFieldProjections`, `validDropField`, `verifyMirStructure`, and
  `scopedDropTypes` ensures those shapes receive explicit positional
  projections and tag-guarded lowering instead of folding to action-free
  components. Union tag resolution requires a module-unique error-union
  success role and rejects bare, missing-role, or multi-role layouts with
  `zc::none` instead of treating union bytes as a payload layout; every active
  alternative step emits its own i32 tag `SwitchInt` guard so inactive
  payload storage is never read or dropped. Optional object fields are
  rejected in HIR within the qualified `containsOptionalObjectSemanticType`
  boundary (`Object`, `Tuple`, `FixedArray`, and `Union`, but not `Nominal`
  fields) and `supportsValueType` with ZOM4099; nominal-nested optional objects
  fail closed in the carrier and drop overlay and in discovery, projection
  validation, and expansion.
- Owned `dyn` values require explicit verified storage evidence before a
  non-trivial drop thunk may run. Verified `ErasureSiteFact` facts separate
  the ownership place/generation from the payload slot and carry site, storage
  class, drop-triviality, payload-slot identity, per-generation live interval,
  first-stage rejection evidence, and proof snapshot through MIR into LIR;
  shared constant erasure is rejected for any concrete type with a non-trivial
  drop action, and `allowsConstantData` combines its const-receiver method
  check with recursive drop-triviality without accepting an empty method list
  or opaque placeholders by vacuity. `SharedConstant` requires both compile-time
  constant materializability and the recursive zero-obligation closure; a
  drop-trivial but runtime-computed local value (such as `Second { tag }`) is
  classified `LocalTemporarySlot` with a per-generation slot, and concrete
  replacement retires the old generation and rebinds a fresh paired payload;
  non-trivial erasures are admitted only as a distinct
  `LocalTemporarySlot` whose lifetime covers the ownership generation for
  non-escaping local `AnnotatedInitializer` or a verified same-scope computed
  local `AssignmentRhs` move. `Return`, `Argument`, escaping `AssignmentRhs`,
  `AggregateField`, and escaping `AnnotatedInitializer` coercions are rejected
  at the first stage with verified evidence (HIR for source-shape rejection,
  ownership/MIR for lifetime/generation rejection), and move/alias/copy rules
  reject any ambiguous owner, stale generation, or duplicating copy. The
  unified `ObligationClass` table makes only static `Copy+ && Linear-` over a
  recursively drop-trivial concrete closure with zero `Linear` obligations
  actionless, while a `Copy+ && Linear+` owned existential and any static
  `Copy+ && Linear-` view over a concrete closure with cleanup or `Linear`
  obligation still emit `LogicalDropDynamicAction`; concrete marker decisions
  and interface-required static markers are distinct, cast-specific proofs
  allow only the closed static-weakening transfers and preserve the
  underlying obligation, and a complete aggregate fold retains every child
  obligation and reaches exactly one native discharge per nested dynamic
  action.
- Zero-sized object fields, union or error-union alternatives, fixed-array
  elements, root values, and erased concrete payloads with declared `deinit`
  receive a non-null sentinel of alignment `max(1, align_of(T))` and
  read-only or writable mutability matching the receiver union; the sentinel
  never aliases parent or sibling storage, except that instances satisfying
  the exact read-only shared exception (immutable across the concrete `deinit`
  and every dynamic method receiver of the target interface and reachable
  ancestor interfaces, and strictly address-unobservable) may share a
  read-only module-global sentinel across overlapping lifetimes. Every other
  overlapping zero-sized instance gets an independent `FrameSentinelStorage`
  slot (or independent per-generation payload slot) guaranteeing address
  uniqueness or the case fails closed, no shared writable module global is
  admitted, and erased payload writability is derived from the union of the
  concrete `deinit` receiver and all interface/ancestor dynamic method
  receivers. LIR carries verified `GlobalData` storage class/size/alignment and
  frame sentinel storage with explicit alignment. The recorded baseline
  `8b9b167c` parent-slot address behavior is replaced before G4 drop
  acceptance, and unsupported alignment or array cases fail closed.
- The vtable prefix words, slot count, and drop slot are bounded and verified
  by one closed `InterfaceVtableLayout` table keyed by the full closed
  `InterfaceInstanceId` (interface definition plus canonical type arguments):
  `M`, `A`, ordered `ancestorInterfaces`, and checked `M + A + 1` total;
  `lir::Vtable` is validated field-by-field against that layout, every
  ancestor target shares the child's canonical concrete source type, and each
  `DropRecipeBinding` is keyed by `(concreteSourceTypeId,
  principalInterfaceId)`/`vtableOrdinal` so each concrete implementation binds
  its own recipe and thunk.
  `Statement::vtableSlotLoad` carries
  `(destinationOrdinal, vtablePointerOrdinal, interfaceId, role, slotIndex)`
  with the full instance key and no self-reported total. The verifier owns
  typed provenance for pointer bases, projected memory loads, parameter and
  return transfers, CFG joins, and block parameters: a fat pointer aggregate
  is never a vtable base, and only `VtableAddr`, a proven fat-pointer `vtable`
  field, ancestor slot upcast, or matching block transfer can produce a vtable
  pointer. `PairOrigin` propagates from initialized existential pair loads
  through `VtableSlotLoad` results to `IndirectCall` call sites, where the
  callee role must exactly match the call site (`Method` for virtual method
  dispatch, `Drop` for dynamic drop, `Ancestor` never a callee) and `arg0`
  must be the paired payload pointer from the same initialized slot; missing,
  mismatched, or conflicting provenance, fat-pointer-as-base, unpaired
  receiver or callee, null method-slot indirect calls, role-mismatched calls,
  and non-`unit(pointer(0))` drop-role indirect calls are rejected. The
  `MarkerBitmapProof` derives only from the checked `MarkerProofEngine::prove`
  decisions published at the `VerifiedCheckedModule` boundary and binds
  concrete identity, per-marker decisions, requester/proof snapshot, and
  target layout before LIR/LLVM validation; reserved bits, concrete
  size/alignment, and target data layout are validated before vtable
  publication/emission. Drop thunks require internal linkage and the
  `unit(pointer(0))` signature; `kNullVtableFunctionIndex` is the single null
  encoding, post-prefix slot addressing is exact and overflow-checked,
  `M + A + 1` arithmetic is checked, and super-vtable ordinals resolve to the
  exact matching ancestor instance for the same concrete source type. Opaque
  incomplete tables keep canonical length with null method placeholders.
- The runtime archive and inspector keep a clean boundary: no new runtime
  symbol is introduced, `__zom_heap_*` allocator validation from RFC 0068 is
  unchanged, and removing `__zom_drop` prevents generated objects from
  depending on a no-op entry that does nothing.

## Drawbacks And Risks

- The union structural marker extension changes a canonical checker signature
  facts codec (new structural subject and step tags). All producers, codecs,
  and oracles must move together; a stale oracle or missing codec arm must
  fail tests.
- Extending vtable layout changes LLVM vtable globals from a plain pointer
  array to a prefixed structure with a drop slot, adds the closed
  `InterfaceVtableLayout` table, and strengthens the LIR verifier with typed
  vtable provenance, field-by-field vtable validation, and proof-snapshot
  binding. Existing tests that inspect method indices or upcast slots remain
  valid for method/ancestor indices, but vtable initialization, provenance,
  and inspection tests need updates for the prefix, layout table, and final
  slot.
- Realizing the vtable drop slot requires emitting drop thunks and carrying
  verified erasure-site and lifetime facts through MIR so every concrete
  erasure has the right storage class. Escaping owned `dyn` erasure may be
  deferred or fail closed until a storage strategy lands, which reduces
  initial G4.2 coverage but preserves safety. Non-trivial `Return`, `Argument`,
  escaping `AssignmentRhs`, `AggregateField`, and escaping
  `AnnotatedInitializer` erasures fail closed until the follow-up storage RFC
  is accepted; safe non-escaping local initializers and verified same-scope
  computed local assignments remain admitted with explicit facts.
- Removing `__zom_drop` is a runtime archive/API removal. It is safe because
  no production compiler path calls it and the symbol is a no-op, but runtime
  C tests and coverage requirements must be updated in the same change, RFC
  0068 must be updated during G4.3, and the existing verifier negative
  regression must be preserved rather than deleted.
- Drop plans and LIR lowering become larger for unions and dynamic dispatch.
  Deterministic order, the canonical `ObjectTypeData.fields` object cleanup
  order, and verifier cross-checks limit blast radius; each phase has its own
  regression suite and can be reverted independently.
- A union value type carrying multiple `(valueType, successType)` error-union
  roles in one module fails closed at G4.1 because `unionAlternativeTag`
  requires a module-unique recorded role. Per-local disambiguation through
  `FunctionLowerer::localSuccesses` is tracked in the review tracker's
  follow-up table as a non-blocking follow-up.

## Alternatives Considered

- **Handle object types in LIR only.** Rejected: marker proof and drop plan
  would still disagree, producing action-free or missing components. The
  single-source field traversal must start at the marker proof and drop plan.
- **Drop union alternatives without active-tag guards.** Rejected:
  enumerating alternatives without a tag guard would drop inactive
  alternatives. The design instead validates variantless alternative
  positional projections and emits an i32 tag `SwitchInt` guard at every
  active alternative step in LIR.
- **Add a separate union direct-action bypass in the drop plan.** Rejected:
  it duplicates the existing four-branch `foldProjectionTree` and the
  `NominalEnum` tagged-payload model. Reusing `storedFieldProjections`,
  `validDropField`, `verifyMirStructure`, and LIR tag guards keeps one
  tagged-aggregate path.
- **Lower bare unions using a type-punned byte layout.** Rejected: an untagged
  union has no active payload identity. Its drop must fail closed, not guess.
- **Use `__zom_drop(void*)` as a universal runtime hook.** Rejected for the
  reasons in the disposition section: one untyped entry cannot express
  structured cleanup, declared `deinit`, or vtable dispatch, and would keep a
  no-op in every binary.
- **Add a runtime drop thunk helper.** Rejected: the drop thunk is a
  compiler-synthesized module-local function that directly invokes the
  concrete static cleanup; no runtime helper is required.
- **Make the drop slot conditional on local upcast use.** Rejected: slot
  indices must be a property of the principal's closed hierarchy, not of a
  module's local use sites, otherwise caller and callee vtables disagree on
  the drop slot index.
- **Treat `&dyn` as an owned existential and drop the referent.** Rejected:
  references are non-owning in Chapter 14 and would cause use-after-free and
  double drops.
- **Block all G4 normal-path work on G3 unwind or source `new`/`delete`.**
  Rejected: normal-path cleanup is independent and is needed by G2 and the
  current language contract. Unwind landing pads and source allocation are
  explicit non-goals.

## Compatibility And Rollout

This is a pre-1.0 compiler and runtime contract on the current develop
baseline. No released user syntax or source API is changed. Rollout is staged
by the phases in the reference design:

1. Land G4.1 with checker marker schema updates (Union structural subject
   and alternative step), object/union discovery in `hasDropComponent`,
   `storedFieldProjections`, `validDropField`, and `scopedDropTypes`, object
   and union positional projections validated by `verifyMirStructure`, the
   unified `ObligationClass` classification through projection, cast, and
   resource discharge, `MirRvalueKind::ErrorUnion` initialization plans,
   qualified optional-object HIR rejection with ZOM4099, tag-guarded union LIR
   lowering that requires a module-unique recorded error-union role, object
   LIR expansion in reverse canonical `ObjectTypeData.fields` order, and
   preservation of the existing fail-closed `expandBuiltin` root/non-leaf
   guard.
2. Land G4.2 with the dynamic action chain, the closed
   `InterfaceVtableLayout` and `Statement::vtableSlotLoad` provenance proof,
   vtable prefix/drop-slot layout, internal drop thunk emission, proof-snapshot
   bitmap binding and metadata validation, typed zero-sized sentinels, LLVM
   updates, and verified MIR erasure-storage evidence and fail-closed guards.
3. Land G4.3 removing `__zom_drop` after no production or test path needs it,
   updating RFC 0068, the runtime archive, runtime tests, the preserved
   `lir-verifier-test` negative regression, LIR verifier, coverage
   requirements, and documentation in one atomic change.
4. Keep G2 and G3 consumers on the same drop action inventory; G3 landing pads
   adopt the G4 actions when they land.

Affected generated or checked-in artifacts include canonical signature-facts
oracles that encode marker structural subjects and component steps, LIR/LLVM
translation expectations for vtable globals and drop thunks, runtime coverage
required-source lists, and design notes naming the runtime symbol set. No
persisted file format or released ABI depends on the internal changes. Rollback
for each phase is a direct revert of that phase's commit; removing `__zom_drop`
can be reverted by restoring the source file and its symbol/coverage entries.

## Documentation And Teaching Plan

Update `docs/spec/chapters/03-types.md` for the vtable prefix words, method,
ancestor, and drop slots, drop thunk signature, and owned versus borrowed
`dyn` cleanup. Update `docs/spec/chapters/11-error-handling.md` for error-union
tagged payload cleanup and fail-closed untagged unions. Amend
`docs/spec/chapters/14-memory-management.md:150` in the same implementation
change to replace the reverse-initialization-order/initialized-prefix rule
for structural objects with reverse canonical `ObjectTypeData.fields` order
over the actual initialized field set, and add the all-shape cleanup table
and non-owning slice/reference rules; the differing literal/declaration-order
and non-prefix partial-initialization regression cases must accompany the
spec edit. Update
`docs/design/ir/runtime-allocator-abi.md` and `docs/design/ir/lir.md` to remove
`__zom_drop` from the closed runtime set and document the G4.1/G4.2 lowering
contracts, and update `docs/design/ir/task-runtime-abi.md` to state that no
runtime drop entry remains. Update `docs/design/remaining-work-task-list.md`
G4 status as phases land. Contributors should read the marker-proof object and
union paths, `overlay-drop-plan.cc`, `drop-elaborated-mir.cc`,
`lir-drop-lowerer.cc`, `lir-error-lowering.cc`, `lir-legalization.cc`,
`lir-module-lowerer.cc`, and `llvm-translator.cc` vtable
emission together as the full teaching path.

## Operational Readiness

No daemon, service, or persistent migration is introduced. The runtime archive
must continue to build as C11 with `C_EXTENSIONS OFF` and `-fno-sanitize=all`
on Linux x86-64/AArch64 and macOS arm64/x86-64. The vtable layout uses the
target data layout for pointer-sized prefix words and alignment; the initial
admitted targets are the existing 64-bit platforms. Drop thunks are emitted as
internal-linkage module-local functions and need no link or inspection profile
changes beyond the existing runtime symbol rules. Coverage and CI gates must
be updated in the same commits as code changes: extend the coverage checker
for the line-level runtime-file criterion, remove `runtime/drop.c` from the
coverage validator requirement when the file is deleted, and keep canonical
oracles fresh for the marker schema change.

## Acceptance Criteria

- The RFC is indexed in `docs/rfc/README.md` as `REVIEW` with empty `approvers`,
  and this file passes `scripts/check-rfc.py`.
- The fourteen-shape table and all boundary rows (slice, dynamic array, generic
  instantiation, unwind, source `new`/`delete`) are documented with explicit
  fail-closed rules.
- G4.1 proves object fields are discovered through `hasDropComponent` and
  `scopedDropTypes`, projected and validated through `storedFieldProjections`,
  `validDropField`, and `verifyMirStructure` without changing the
  nominal-only `ownedStructure`, and dropped in reverse canonical
  `ObjectTypeData.fields` vector order (encoded field-name key order, not
  declaration order) across marker proof, drop plan, MIR verification, and LIR
  expansion, while preserving the existing fail-closed `expandBuiltin`
  root/non-leaf guard. Object field initialization follows source/literal
  order, and the same change amends Chapter 14:150 so cleanup drops the
  actual initialized field set in reverse canonical vector order, skipping
  uninitialized fields regardless of canonical position, with tests where
  literal/declaration order differs from canonical order and partial
  initialization is not a canonical prefix or suffix (including a non-prefix
  initialized set). Optional object fields are rejected in HIR
  with ZOM4099 within the qualified boundary
  (`containsOptionalObjectSemanticType` over `Object`, `Tuple`, `FixedArray`,
  and `Union` but not `Nominal` fields; `collectCallableHeader` and
  `supportsValueType`), while `Nominal`-nested cases are rejected by the later
  carrier/drop overlay and drop discovery, projection validation, and
  expansion fail closed. Zero-sized object fields, union alternatives,
  fixed-array elements, root values, and erased concrete payloads with
  declared `deinit` use a non-null sentinel of alignment `max(1, align_of(T))`
  and receiver-matching read-only or writable storage, never the parent
  aggregate's actual storage and never a shared writable module global; every
  instance has distinct live identity except that instances meeting the exact
  Single shared-sentinel read-only exception (strictly immutable across the
  concrete `deinit` and every target/ancestor dynamic method receiver, and
  strictly address-unobservable) may share the read-only module-global
  sentinel across overlapping lifetimes, while every other overlapping
  instance receives an independent `FrameSentinelStorage` slot (or
  per-generation payload slot) or fails closed. LIR carries verified storage
  class/size/alignment metadata; unsupported alignment or array cases fail
  closed.
- G4.1 proves error-union tagged payload cleanup projects alternatives in
  canonical order as variantless positional fields, resolves each alternative
  tag through `ModuleLowerer::unionAlternativeTag` requiring a unique
  recorded error-union success role (tag zero for success and `1..n` for
  residuals), emits an i32 tag `SwitchInt` guard for every active alternative
  step in `FunctionLowerer::guardVariants`/`lowerDrop`, maps payload offsets
  through `ModuleLowerer::extractionIndex` to `record.payloadFields[tag]`,
  drops only the active tag, covers zero-sized payloads with their sentinel
  receivers, and rejects bare, missing-role, or multi-role tagged layouts
  fail-closed; per-local multi-role disambiguation through
  `FunctionLowerer::localSuccesses` is tracked as a non-blocking follow-up.
- G4.2 proves owned `dyn` values carry the two-word carrier, invoke the final
  vtable drop slot at canonical index `M + A` with a verified `unit(pointer(0))`
  internal-linkage thunk, keep canonical slots across opaque `!complete`
  tables, preserve the underlying obligation and generation through
  cast-specific proofs (`DynErase`, `DynUpcast`, `UnionInject`,
  `CheckedPayload`, `Identity`) within the closed static-weakening transfer
  table, and produce a complete aggregate fold where nested dynamic actions and
  error-union active-branch children reach exactly one native discharge and one
  LIR drop call and no `None` or `LinearOnly` root suppresses a descendant
  obligation. It never drops through `&dyn`, `&mut dyn`, or raw pointers,
  rejects shared-constant erasure of a concrete type with non-trivial drop
  glue or any writable receiver in the receiver union, and separates ownership
  place/generation from payload slot, proving payload lifetime per generation
  with the storage-class rule (slotless `SharedConstant` only for compile-time
  constant, recursively zero-obligation, read-only-receiver values;
  `LocalTemporarySlot` with a dedicated payload slot for runtime-computed
  drop-trivial values such as `Second { tag }` and non-trivial values), and
  assigning rejection to the first stage with verified evidence: HIR rejects
  source shapes/sites, ownership/MIR rejects escape or generation failures
  with `ErasureRejectionFact`, and LIR fails closed only as a malformed-input
  backstop. The unified `ObligationClass` table governs projection, cast
  transfer, and resource discharge; concrete marker decisions and
  interface-required static existential markers are distinguished, with a
  static `Copy+ && Linear-` owned existential actionless only when its
  verified concrete closure is recursively drop-trivial with zero
  Linear/resource obligations, static `Copy+ && Linear+` carrying the dynamic
  action, and any concrete cleanup or `Linear` obligation retained and
  discharged even through a weaker static interface view. Vtable metadata
  carries `concreteSizeBytes`, `concreteAlignment`, and the
  `MarkerBitmapProof` bound to the checked `MarkerProofEngine::prove`
  decisions published at `VerifiedCheckedModule`, binding concrete identity,
  per-marker decision bindings, requester/proof snapshot, and target layout
  (four core markers at bits `0..3` in canonical definition key byte order,
  reserved bits `4..63` zero, over-64 fail closed), `methodSlotCount`,
  `ancestorSlotCount`, and `dropThunkFunction`, validated field-by-field
  against the closed `InterfaceVtableLayout` table keyed by full closed
  `InterfaceInstanceId`; every ancestor `superVtableOrdinals[k]` target is
  validated to have the same canonical concrete source type as the child
  vtable, each `DropRecipeBinding` is keyed by `(concreteSourceTypeId,
  principalInterfaceId)`/`vtableOrdinal` so multiple concrete implementations
  of one interface keep distinct recipes and thunks; each drop-trivial concrete
  type identity has its own independent callable non-null internal no-op drop
  thunk, reusable only across multiple interface vtables or same-principal
  weakening views of that same concrete type identity, and cross-concrete
  sharing or reuse of any thunk (including a no-op thunk) is rejected by the
  LIR module verifier; and size, alignment,
  reserved bits, target data layout, and checked `M + A + 1` arithmetic are
  validated before publication and again before LLVM emission, with
  `kNullVtableFunctionIndex` as the single null encoding.
  `Statement::vtableSlotLoad` carries
  `(destinationOrdinal, vtablePointerOrdinal, interfaceId, role, slotIndex)`
  with the full instance key and no self-reported total, and the verifier owns
  typed provenance for pointer bases, projected memory loads, parameter and
  return transfers, CFG joins, and block parameters, including `PairOrigin`
  propagation to slot loads and call sites, rejecting fat-pointer-as-base,
  missing/mismatched/conflicting provenance, null method-slot calls,
  role-mismatched calls, ancestor slots used as callees, unpaired receivers or
  callees, and non-`unit(pointer(0))` drop-role indirect calls. LLVM emits
  `{ i64 size, i64 align, i64 marker_bitmap, [M + A + 1 x ptr] }` with exact
  post-prefix addressing (`VtableAddr` returning field 3 slot 0) and verified
  writable/read-only global storage and alignment metadata; zero-sized
  writable or address-observable receiver instances use independent
  `FrameSentinelStorage` slots, no shared writable module global is admitted,
  and a shared read-only sentinel is limited to immutable,
  no-writable-receiver, address-unobservable zero-sized values. Untagged or
  unsupported existential layouts fail closed.
- G4.3 proves `__zom_drop` is removed from `runtime/CMakeLists.txt`, the
  archive, the closed LIR runtime symbol set, runtime tests, and coverage
  requirements, the stale planning references in `docs/plan/2026-q4.md` and
  `docs/design/remaining-work-task-list.md:290` are updated, RFC 0068 is
  updated during G4.3 to remove its closed-set reference, the negative
  regression in `lir-verifier-test` is preserved as an outside-domain rejection
  test whose two fixtures use the mandatory non-contiguous source spelling and
  therefore produce zero exact-symbol test matches, and the exact-symbol
  `git grep -n -E
  '(^|[^A-Za-z0-9_])__zom_drop([^A-Za-z0-9_]|$)' -- .` check passes with only
  the precise historical tracking and RFC 0069 proposal exemptions listed in
  the disposition section, while `runtime/alloc.{h,c}` and executable
  inspection remain clean and no new runtime drop symbol is added.
- G2 and G3 interface contracts are recorded and G3 landing pads are explicitly
  out of G4 scope.
- Required verification gates on the frozen implementation commits pass:
  debug unit matrix on Linux and macOS, the Linux LLVM backend job, direct
  runtime C ABI test, line-level coverage of at least 75 percent over the
  executable LCOV-line denominator for non-exempt changed non-LLVM compiler and
  runtime files against the frozen diff base in
  `tests/coverage/implementation-series-base.txt`, and the repository gates
  listed in the Test Plan.

## Implementation Plan

1. Verify and keep green the G4.1 marker and discovery contract already
   delivered by PR #102 at baseline `8b9b167c` (`413c08e0` implementation and
   `a57ffd7c` test alignment): the Union structural subject (`0x06`) and
   alternative step (`0x07`) codecs and validators in `signature-facts`,
   `signature-fact-records`, `signature-impl-source`, and `checked-facts-codec`;
   the six-entry core policy vector (`Tuple`, `Object`, `FixedArray`,
   `NominalStruct`, `NominalEnum`, `Union`); the object/union branches in
   `hasDropComponent`, `storedFieldProjections`, `validDropField`,
   `verifyMirStructure`, and `HirBuildContext::scopedDropTypes` in canonical
   `ObjectTypeData.fields` vector order; the qualified non-`Nominal`
   optional-object HIR rejection through `containsOptionalObjectSemanticType`,
   `collectCallableHeader`, and `supportsValueType`; and nominal-only
   `ownedStructure`. These are baseline acceptance and regression invariants,
   not open implementation instructions. The remaining G4.1 increments are the
   Chapter 14 order amendment alignment and the zero-sized sentinel correction;
   G4.2 and G4.3 remain to be implemented.
2. Keep green the baseline G4.1 object/union positional-projection and
   initialization contracts delivered by PR #102 at `8b9b167c`:
   `storedFieldProjections` object/union branches in
   `overlay-drop-plan.cc:319-351`; `validDropField` object/union branches in
   `ownership-event-overlay.cc:510-520`; `verifyMirStructure` validation in
   `compiler/mir/built-mir.cc:391-405`; `MirRvalueKind::ErrorUnion`
   initialization plans admitted in `overlay-project.cc:321` and
   `ownership/facts/init.cc:201`; and object/union LIR expansion in reverse
   canonical `ObjectTypeData.fields` order and canonical alternative order in
   `lir-drop-lowerer.cc:228-240` while preserving the fail-closed
   `expandBuiltin` final check. The remaining G4.1 increment is aligning the
   actual-initialized-set partial object cleanup with the amended Chapter 14
   order and the zero-sized sentinel correction; the unified `ObligationClass`
   aggregate-fold behavior is specified under item 4.
3. Keep green the baseline tag-guarded union/error-union lowering delivered by
   PR #102 at `8b9b167c`: `ModuleLowerer::unionAlternativeTag` requires a
   unique recorded role in `errorUnionSuccesses` and returns `zc::none` for
   missing or multi-role layouts; `expandBuiltin` validates `carrier(id)` and
   `unionAlternativeTag` at `lir-drop-lowerer.cc:234-240`;
   `FunctionLowerer::guardVariants` emits per-alternative i32 tag `SwitchInt`
   guards through `isUnionAlternativeStep` at `lir-drop-lowerer.cc:439-445`;
   and `ModuleLowerer::extractionIndex` maps canonical positions to
   `record.payloadFields[tag]` at `lir-legalization.cc:369-380`, with failures
   returning `InvalidMir`/`UnsupportedFeature`. The open increment is the
   verified sentinel storage extension: extend LIR `GlobalData` with verified
   `ReadOnly`/`Writable` storage class, `sizeBytes`, and `alignmentBytes`, and
   add `FrameSentinelStorage` plus `Statement::frameSentinelAddr` for
   mutability-correct distinct live storage with explicit alignment. Under the
   unified overlap rule, a read-only module sentinel may be shared across
   overlapping lifetimes only for the exact immutable (all concrete `deinit`
   and target/ancestor dynamic method receivers shared-reference, none
   writable) and strictly address-unobservable zero-sized exception; every
   other overlapping instance requires its own independent
   `FrameSentinelStorage` slot (or per-generation payload slot) guaranteeing a
   unique address or fails closed, and no shared writable module global is
   admitted. Per-local multi-role disambiguation remains a non-blocking
   follow-up.
4. Produce `LogicalDropDynamicAction` from the ownership overlay with verified
   dispatch evidence, carry it through executable MIR, map it in
   `zomc-native.cc`, and add LIR `NativeDynamicDrop` resolution and lowering.
   Use the unified `ObligationClass` classification in projection/fold, cast
   transfer, and resource discharge; decouple the root class from descendant
   retention so a `None` or `LinearOnly` root never suppresses a child,
   error-union active-branch, or concrete underlying obligation; distinguish
   concrete marker decisions from interface-required static existential markers
   and allow only the closed static-weakening transfers through `DynErase`,
   `DynUpcast`, `UnionInject`, `CheckedPayload`, and `Identity`; ensure a
   complete aggregate fold reaches exactly one native discharge and one LIR
   drop call per nested dynamic action; and verify all four Copy/Linear
   combinations through executable MIR.
5. Add the closed `InterfaceVtableLayout` table to `lir::Module` keyed by the
   full closed `InterfaceInstanceId` (interface definition plus canonical type
   arguments) and validate each `lir::Vtable` field-by-field against its
   layout, including ancestor instance keys and same-concrete-source-type
   equality for every `superVtableOrdinals[k]` target. Extend LIR vtable
   metadata with `concreteSizeBytes`, `concreteAlignment`, and
   `MarkerBitmapProof` validated against the checked facts published through
   `MarkerProofEngine::prove` and `CheckedModuleBuilder::build`/
   `VerifiedCheckedModule` (concrete identity, four per-marker decisions and
   bindings in canonical definition key order, requester and proof snapshot
   revisions, target layout id and authenticated metadata; bits `0..3`,
   reserved bits zero, fail closed above 64), `methodSlotCount`,
   `ancestorSlotCount`, and `dropThunkFunction`; validate size/alignment/
   reserved bits and target data layout against the authenticated proof both
   before publication and before LLVM emission; bind each `DropRecipeBinding`
   one-to-one to `(concreteSourceTypeId, principalInterfaceId)`/`vtableOrdinal`
   so multiple concrete implementations of one interface keep distinct recipes
   and thunks; each drop-trivial concrete type identity emits its own
   independent callable non-null internal no-op thunk, reusable only across
   multiple interface vtables or same-principal weakening views of that same
   concrete type identity, and the module verifier rejects sharing or reuse of
   any drop thunk (including a no-op thunk) across different concrete type
   identities. Change `Statement::vtableSlotLoad` to carry
   `(destinationOrdinal, vtablePointerOrdinal, interfaceId, role, slotIndex)`
   with the full instance key, single null encoding
   `kNullVtableFunctionIndex`, checked `M + A + 1` and exact post-prefix
   addressing; emit prefix words and the final drop slot while keeping opaque
   `!complete` tables at canonical length with initialized ancestor slots;
   emit LLVM struct `{ i64 size, i64 align, i64 marker_bitmap, [M + A + 1 x
   ptr] }` with `VtableAddr` at field 3 slot 0 and verified global storage
   class, size, and alignment; synthesize internal-linkage drop thunks with
   the `unit(pointer(0))` contract; and implement verifier-owned typed
   `AbiProvenance` for pointer bases, projected memory loads through
   `TakeAddress`/`LoadField`/`StoreField`, parameter and return transfers, CFG
   joins and block parameters, direct `VtableAddr`, fat-pointer extraction,
   and ancestor upcast, including `PairOrigin` propagation to `VtableSlotLoad`
   results and `IndirectCall` call sites, rejecting fat-pointer-as-base,
   missing/mismatched/conflicting provenance, role-mismatched, unpaired, and
   null method-slot indirect calls, ancestor slots as callees, and drop-role
   signature mismatches.
6. Enforce the owned `dyn` payload storage safety invariant by extending
   `allowsConstantData` with a recursive drop-triviality check and read-only
   receiver-union check, separating ownership place/generation from the payload
   slot, carrying verified `ErasureSiteFact` records (`SharedConstant`,
   `LocalTemporarySlot`, `Rejected`) with storage class, payload-slot identity
   (present only for `LocalTemporarySlot`), per-generation lifetime, first-stage
   rejection evidence, and proof snapshot through MIR into LIR instead of using
   the function-wide `escapingErasure` flag, classifying as `SharedConstant`
   only compile-time materializable immutable constants whose concrete closure
   is recursively drop-trivial with zero Linear/resource obligations and whose
   receiver union requires no writable receiver while runtime-computed
   drop-trivial locals such as `Second { tag }` keep dedicated local payload
   slots with per-generation rebinding, defining alias, move, copy, reborrow,
   and generation transition rules, retaining safe computed local
   `AssignmentRhs` same-generation moves, allowing non-escaping local
   `AnnotatedInitializer` temporary slots for non-trivial values, rejecting
   `Return`, `Argument`, escaping `AssignmentRhs`, `AggregateField`, and
   escaping `AnnotatedInitializer` at the first owning stage (HIR for
   source-shape sites, ownership/MIR with `ErasureRejectionFact` for escape or
   generation failures, LIR only as internal backstop), and recording
   cross-scope or heap-boxed storage as a follow-up RFC.
7. Remove `__zom_drop` from the runtime archive, LIR runtime domain, runtime
   tests, coverage requirement list, design notes, RFC 0068's closed-symbol
   list, `docs/plan/2026-q4.md` lines 401-402, 1632, 1651, 1683, 1686, and
   1691, and `docs/design/remaining-work-task-list.md:290` in the G4.3 closure
   change after G4.1 and G4.2 are green; preserve the `lir-verifier-test`
   negative regression as an outside-domain rejection test whose two fixtures
   use the mandatory non-contiguous source spelling (for example split string
   literals or `zc::str("__zom_", "drop")`) so there are no exact-symbol test
   matches and no test-record exemption; and enforce the exact-symbol
   `git grep -n -E '(^|[^A-Za-z0-9_])__zom_drop([^A-Za-z0-9_]|$)' -- .` check
   with only the precise documented historical exemptions.
8. Update spec chapters and design notes, run the full debug unit matrix,
   Linux LLVM job, coverage gates, and repository lint on the frozen commits.

## Test Plan

- Build:
  - `cmake --preset debug` and `cmake --build --preset debug` on Linux
    (`ubuntu-24.04`) and macOS (`macos-latest`), followed by
    `ctest --preset debug`, covers the non-LLVM debug unit matrix in the
    `check-unit-tests` job.
  - The Linux-only `check-backend-llvm` job configures the locked LLVM
    toolchain (`cmake --preset llvm ...`), builds `llvm-translation-test`,
    `native-backend-cli-test`, and `zomc`, runs `llvm-translation-test` and
    `ctest --test-dir build-llvm -L llvm`, and validates `backend-llvm`
    coverage with `scripts/check-coverage-lcov.py`. Dynamic vtable, drop thunk,
    and drop slot LLVM assertions belong here; macOS does not run the LLVM
    backend job today.
  - The `generate-coverage` Linux job runs the coverage preset, validates the
    unittests LCOV set, and runs `scripts/run-ownership-coverage.py` plus
    `scripts/check-ownership-coverage.py --check`.
- Unit tests:
  - Add ztest coverage for object field marker proof, `hasDropComponent`
    object and union traversal, `scopedDropTypes` object and union traversal,
    `storedFieldProjections` object and union positional projections,
    `validDropField` object and union validation, `verifyMirStructure`
    positive and negative object and union positional-projection checks,
    reverse canonical `ObjectTypeData.fields` cleanup (including a fixture
    whose source/literal order differs from encoded field-name key order),
    the Chapter 14:150 amendment from reverse initialization/prefix cleanup to
    reverse canonical-key cleanup over the actual initialized set, cleanup of
    the actual initialized field set on partial initialization where the
    initialized set is not a canonical prefix or suffix and uninitialized
    fields are skipped regardless of canonical position, nested postorder
    cleanup, partial initialization, nested declared `deinit`,
    overwrite move-flag guards, fail-closed optional object fields, and HIR
    rejection (`FunctionBodySemanticsUnavailable` / ZOM4099) within the
    qualified `containsOptionalObjectSemanticType` boundary (`Object`, `Tuple`,
    `FixedArray`, and `Union`, not `Nominal`) for parameters, returns, and
    nested containers, while asserting that `ownedStructure` remains
    nominal-only. Add zero-sized receiver tests for object fields, union
    alternatives, fixed-array elements (including multiple element indices and
    the unit fast-path exclusion), direct native invocation, and owned `dyn`
    erasure, asserting non-nullness, alignment `max(1, align_of(T))`, distinct
    identity from parent storage and, for every instance outside the exact
    Single shared-sentinel read-only exception, from sibling addresses; the
    exception (strictly immutable: concrete `deinit` and every target/ancestor
    dynamic method receiver have no writable receiver, and strictly
    address-unobservable) may share the read-only module-global sentinel
    across overlapping lifetimes, while every other overlapping instance has an
    independent `FrameSentinelStorage` slot (or per-generation payload slot) or
    the case fails closed; read-only module sentinel is used only for that
    exact exception, writable `FrameSentinelStorage` storage matches the
    receiver union, no shared writable module global is admitted, no parent
    storage corruption occurs, and
    fail-closed unsupported alignment or length cases. Add coexistence cases
    (recursion, loop-carried live values, two simultaneously live erased
    values, multiple array elements) proving each mutable or
    address-observable instance receives an independent frame/per-generation
    slot, or that the shape is explicitly rejected when distinct slots cannot
    be proved, plus a positive proving an instance meeting the exact immutable
    (all receiver uses shared references) and strictly address-unobservable
    exception may share the read-only module sentinel across overlapping
    lifetimes; add an erasure assertion that the sentinel is the same address
    in the fat-pointer data word and the thunk receiver while direct structural
    drops use it solely as the receiver. Add `Nominal`-nested
    optional-object negative coverage showing the later carrier/drop overlay
    rejects it even though `containsOptionalObjectSemanticType` does not
    traverse `Nominal` fields.
  - G4.1 test alignment already landed in `8b9b167c` via PR #102
    (`413c08e0`, `a57ffd7c`): three expectations were updated with the
    structural union marker proof and canonical union projection, and must
    stay green:
    `tests/conformance/expectations/hir/11-error/error_union_construct_pos_15.check:20`
    (`return move` changed to `return copy` because a copyable error union now
    has a positive structural Copy proof),
    `tests/conformance/expectations/hir/11-error/error_unwrap_lowering_pos_18.check:32`
    (the same `move -> copy` change for the structural Copy proof), and
    `tests/unittests/compiler/lir/lir-legalization-test.cc:780`
    (`positionalField(1, ...)` changed to `positionalField(0, ...)` because the
    aliased error-union payload uses the canonical union alternative index 0,
    not a physical offset).
  - Add ztest coverage for union structural marker proof under Copy/Send
    derivation, explicit-only Linear behavior, and explicit union `Copy`
    conflict rejection, plus `UnionAlternativeStep` canonical codec encoding,
    ownership drop plans retaining error-union alternatives with declared
    actions and keeping copy error unions free of cleanup components,
    error-union success and residual tagged payload drops, builtin error-union
    cleanup guarding each alternative by its tag, copy error-union bindings
    requiring no native drop actions, error-union overwrite guards by move
    flag and tag, nested tuple payloads under the success tag, zero-sized
    payloads, inactive payload non-drop, and explicit rejection of bare,
    untagged, missing-role, or multi-role tagged unions (with per-local
    disambiguation through `FunctionLowerer::localSuccesses` recorded as a
    follow-up).
  - Add ztest coverage for `LogicalDropDynamicAction` production and
    verification across all four Copy/Linear combinations through executable
    MIR, including static `Copy+ && Linear-` with recursively drop-trivial
    concrete closure having no action, static `Copy+ && Linear+` carrying the
    dynamic action, a static `Copy+ && Linear-` interface view over a concrete
    closure with cleanup or `Linear` obligation still carrying and discharging
    the dynamic action, a `None` or `LinearOnly` aggregate root retaining every
    nested child and error-union active-branch obligation, concrete marker
    decisions versus interface-required static existential markers with legal
    `DynErase`/`DynUpcast` static weakening, rejection of enhanced static
    markers or unproved interface-required markers, and rejection of dropped
    undischarged `Linear` obligations, complete aggregate fold retaining nested
    dynamic actions under parent aggregates, cast-specific
    obligation/generation preservation or rejection across `DynErase`,
    `DynUpcast`, `UnionInject`, `CheckedPayload`, and `Identity`, every legal
    `DynErase` source-class to destination-class transfer across all four
    Copy/Linear combinations (action form mapped to the bound thunk) and each
    legal `DynUpcast` static marker weakening separately verified for its
    closed static-view change, both strict-ancestor `dyn I` to `dyn J` with
    fewer required markers and same-principal weakening such as
    `dyn Drawable + Send` or `dyn Drawable + Copy` to `dyn Drawable` reusing
    the original vtable pointer with zero `VtableSlotLoad`/`Ancestor` slot
    load (`tests/unittests/compiler/lir/dyn-upcast-ir-test.cc:111-147`, with
    `expectVtableReuse` at `:66-81` and zero module vtables at `:187-204`), and
    for unchanged underlying concrete obligation, payload slot, generation,
    concrete recipe, the concrete type's own callable non-null drop thunk slot
    (a callable non-null no-op drop thunk for a drop-trivial concrete type),
    vtable selection, and concrete bitmap preservation — explicitly asserting
    that a no-cleanup, no-`Linear` concrete value under same-principal Copy
    weakening from `dyn Drawable + Copy` (static class `None`, action-free) to
    `dyn Drawable` (static class `LogicalOnly`) reuses the original vtable and
    that concrete type's own callable non-null no-op drop thunk slot while
    emitting `LogicalDropDynamicAction` at the destination, never asserting the
    static action is unchanged, plus a positive where two distinct
    drop-trivial concrete types each bind an independent callable non-null
    internal no-op drop thunk while one drop-trivial concrete type reuses its
    own no-op thunk across multiple interface vtables and same-principal Copy
    weakening views, plus a negative where a no-op drop thunk is shared or
    reused across different concrete type identities and is rejected by the
    LIR module verifier, plus a negative where a vtable drop thunk slot is null
    or uses a sentinel/empty encoding and must be rejected rather than treated
    as a no-op;
    rejection of unauthorized casts (static change outside the closed
    weakening table, enhancement beyond the concrete proof, same-principal or
    ancestor marker enhancement, a vtable swap or non-same-origin slot load,
    changed Copy/Linear decision beyond the table, or dropped obligation
    without discharge), class-only/ambiguous cast routes, and cast/resource
    discharge agreement; `NativeDynamicDrop`
    through `nativeDropActions`, one
    native discharge and one LIR drop call per nested dynamic action, LIR
    vtable/drop-slot verification, canonical `M + A + 1` sizing and checked
    overflow for complete and opaque `!complete` tables, closed
    `InterfaceVtableLayout` lookup keyed by full closed `InterfaceInstanceId`
    (same interface with different canonical type arguments kept distinct)
    and field-by-field `lir::Vtable` validation, `VtableSlotRole` and
    `slotIndex` positive and negative checks (`Method`/`Ancestor`/`Drop` bounds,
    missing layout, count overflow, module `functionIndices`/`superVtableOrdinals`
    count mismatch, super-vtable interface instance target mismatch and an
    ancestor table built for a different concrete source `SemanticTypeId`,
    `kNullVtableFunctionIndex` single null encoding, and drop thunk
    internal-linkage and `unit(pointer(0))` signature checks), verifier-owned
    typed provenance positive and negative cases for direct `VtableAddr`,
    fat-pointer extraction, ancestor upcast, projected memory loads and stores
    through `TakeAddress`/`LoadField`/`StoreField`, parameter and return
    transfers, CFG joins and block-param joins with matching `InterfaceInstanceId`
    and `PairOrigin`, role-safe joins and role-mismatched calls
    (`VtableCallRoleMismatch = 0x24`: `Method` slot at a drop call site,
    `Drop` slot at a virtual method call site, and an `Ancestor` slot as an
    `IndirectCall` callee), call-site receiver pairing positives and negatives
    (receiver `arg0` and callee loaded from the same initialized existential
    slot accepted; receiver from another slot, generation, or concrete object,
    or a vtable pointer as receiver rejected with `VtableProvenanceMismatch`;
    missing receiver or callee pair origin rejected with
    `VtableProvenanceMissing`), fat-pointer aggregate used as vtable base
    rejection, missing/mismatched/conflicting provenance, null method-slot
    indirect calls, and drop-role indirect-call signature mismatch, drop thunk
    body checks, drop thunk-to-concrete-recipe semantic binding positives and
    mismatch negatives (`VtableDropThunkBindingMismatch = 0x25`, including
    multiple concrete implementations of the same interface each binding their
    own recipe/thunk, a drop-trivial concrete type's own no-op thunk reused
    across its multiple interface vtables and same-principal Copy weakening
    views, two distinct drop-trivial concrete types each binding independent
    callable non-null internal no-op drop thunks, and a no-op drop thunk shared
    or reused across different concrete type identities rejected by the LIR
    module verifier, a thunk swapped between two such implementations, a thunk
    that omits a retained child action, or a thunk that serves the wrong
    concrete identity), ordinary first-class function-pointer and closure
    `IndirectCall` positives that keep the existing signature/carrier
    validation path without any `FunctionSlot` requirement (a regression proving
    the blanket slot rule is not imposed), virtual-dispatch-only slot-source
    rejection, initialized-existential precondition negatives (uninitialized or
    partially initialized pair), paired-load negatives (payload and
    vtable words from different slots/generations or broken by a partial
    overwrite), and concrete-construction `PairOrigin` negatives (complete
    pair write through concrete `DynErase` or static `VtableAddr`-backed
    `buildExistential` with payload concrete type unequal to the vtable
    concrete source type, or with unresolved concrete identity, rejected with
    `VtableProvenanceMismatch`/`VtableProvenanceMissing` with no `PairOrigin`
    created and a lone first-word insert establishing no pair), plus a
    receiver-side upcast/recomposition positive where the payload concrete type
    is unknown in the receiving parameter functions (the baseline fixture
    module itself contains five vtables; parameter `dyn Child` returned as
    `dyn Left` or `dyn Base` using authenticated `AbiPairOrigin{SubI}` and a
    same-origin `Ancestor` slot load, cf.
    `tests/unittests/compiler/lir/dyn-upcast-ir-test.cc:236-253`), and a
    same-principal static weakening reusing the incoming vtable with zero
    module vtables, where zero module vtables belongs only to the binding-only
    synthetic case at `dyn-upcast-ir-test.cc:187-204` (also cf. `:111-147`),
    plus a
    zero-vtable module positive for `dyn` identity passthrough/return
    (`dyn-mutable-return-ir-test.cc:514-529` shape: module vtables and globals
    empty, parameter carrier returned unchanged, authenticated
    `AbiPairOrigin{I}` seeds a local origin without re-proving concrete type)
    and cross-pair/cross-call negatives (passing or returning an operand
    lacking verified `AbiPairOrigin{I}` rejected with `VtableProvenanceMissing`;
    carrying only one word or recombining a data word and vtable word from
    different carriers, calls, slots, or generations, or loading a non-same-origin
    ancestor slot, rejected with `VtableProvenanceMismatch`), and
    `SemanticTypeId` context-authentication
    negatives
    (foreign-context slot, unregistered/stale slot, open type parameter)
    failing closed before layout publication, the
    `allowsConstantData` const-receiver plus recursive drop-triviality gate,
    `CheckedMarkerDecisionSet` target-independent publication (no
    `MachineLayout`/target digest in the HIR handoff) and LIR-only target
    binding, `MarkerBitmapProof` producer-bound four-bit closed encoding
    (concrete
    identity, per-marker decisions and digests, requester/proof snapshot,
    target layout id) with producer/requester/snapshot/concrete identity/target
    layout mismatch rejection at publication and before LLVM emission,
    three-state bit tests proving verified `Positive` sets the bit while
    verified `Negative` and `Unsatisfied` clear it without failing table
    construction (especially a type with no positive `Linear` proof), missing
    or tampered proof fail-closed,
    reserved-bit nonzero rejection, size/alignment validation before
    publication, over-64 fail-closed behavior, exact post-prefix addressing and
    null lowering, and non-owning `&dyn`/`&mut dyn`/raw-pointer behavior.
  - Add per-`CoercionSite` erasure tests: positive non-escaping local
    `AnnotatedInitializer` temporary-slot erasure for non-trivial concrete
    types; positive verified same-scope computed local `AssignmentRhs`
    same-generation move; negative escaping `AnnotatedInitializer`; negative
    escaping, outer, or aggregate `AssignmentRhs`; ownership place versus
    payload-slot separation, per-generation lifetime and transfer tests
    (reassignment, move, return/argument escape, stale generation after
    reassignment), dual-precondition `SharedConstant` classification positives
    with a slotless assertion (compile-time literal/constant aggregate plus
    recursive zero-obligation closure plus all-shared read-only receiver union
    must allocate no local payload slot and point at the module constant datum)
    locked through the complete native lowering path (`zomc-native` through LIR
    to LLVM with no generated payload-slot alloca/store and the module constant
    datum as data pointer), and negatives (runtime-computed drop-trivial value
    such as `Second { tag }` must never be classified `SharedConstant` and must
    stay `LocalTemporarySlot` with a dedicated payload slot; a drop-trivial-looking
    type containing a nested `dyn`/existential or a `Linear` obligation must be
    rejected from shared storage; any `&mut` receiver in the concrete `deinit`
    or interface/ancestor method receiver union must reject `SharedConstant`
    and require writable storage; a `SharedConstant` fact carrying a payload
    slot or a `LocalTemporarySlot` fact lacking one fails LIR backstop
    verification), the
    `dyn-mutable-return-ir-test.cc:370-388` computed-replacement shape kept
    green with old-generation retirement and fresh generation/slot binding plus
    coherent paired re-initialization, alias, move, reborrow, copy, and
    lifetime transition rules (including a rejected copy of a non-trivial owned
    `dyn`); positive drop-trivial and negative non-trivial cases for each of
    the four escaping classes `Return`, `Argument`, `AssignmentRhs`, and
    `AggregateField`, including first-stage rejection evidence
    (`ErasureRejectionFact` at ownership/MIR rather than relying on LIR
    backstops, HIR for source-shape sites), a table with empty
    `functionIndices` and an opaque null-placeholder table to prove
    `allowsConstantData` cannot be bypassed, and negative cases for
    missing/mismatched/stale-generation `ErasureSiteFact` evidence through MIR
    and LIR.
  - Add LLVM translation tests for the `{ i64 size, i64 align, i64
    marker_bitmap, [M + A + 1 x ptr] }` struct, prefix words at `-24`/`-16`/`-8`
    on 64-bit targets, `VtableAddr` returning field 3 slot 0 (`base + 24`),
    ancestor slots pointing at target post-prefix slot zero, method
    placeholders lowering to `ptr null`, internal drop thunks, and indirect
    drop slot loads with `VtableSlotRole::Drop`. Add native receiver behavior
    tests for zero-sized `deinit` receivers: a read-only `private constant`
    sentinel for the exact immutable (concrete `deinit` and every dynamic
    method receiver of the target and reachable ancestor interfaces contain no
    writable receiver) and strictly address-unobservable exception, including
    a positive proving such instances may share that read-only sentinel across
    overlapping lifetimes (recursion, loop with two live values, two
    simultaneously live erased values); writable receiver storage as
    `FrameSentinelStorage` allocas with explicit alignment, no shared writable
    module global, and every other overlapping zero-sized instance (mutable or
    address-observable, including nested aggregates and multiple array
    elements) receiving its own independent `FrameSentinelStorage` slot or
    per-generation payload slot with unique address, or failing closed when
    distinct slots cannot be proved; receiver-union writability for both
    zero-sized and nonzero-sized erased payloads (a `&mut` dynamic method or
    ancestor receiver forces writable storage); and direct native invocation
    showing receiver mutation does not corrupt parent/sibling storage.
  - Update `tests/unittests/runtime/drop-test.cc` removal and
    `tests/unittests/runtime/runtime-c-abi.c` in G4.3; the runtime C ABI
    test (`runtime-c-abi-test`, ctest `runtime-c-abi`) links the delivered
    archive and entry object directly and must continue to pass on Linux and
    macOS without `__zom_drop`.
  - Preserve the existing `lir-verifier-test` negative regression:
    `lir-verifier-test.cc:1184` becomes the negative `__zom_drop` declaration
    rejection asserting `ExternSymbolNotInRuntimeDomain`, and
    `lir-verifier-test.cc:1241` remains a negative test asserting the same
    outside-domain fault after G4.3. The two fixtures must use the mandatory
    non-contiguous spelling (for example split string literals or
    `zc::str("__zom_", "drop")`) so the exact grep has zero test-source
    matches; no fixture-record exemption is allowed. Add negative checks that
    `runtime/drop.c` is absent from coverage
    required sources, that `drop-test` is absent, and that the exact-symbol
    `git grep -n -E '(^|[^A-Za-z0-9_])__zom_drop([^A-Za-z0-9_]|$)' -- .`
    reports matches only in the precise historical tracking documents and the
    RFC 0069 proposal/tracker exemptions in the disposition section, with zero
    matches in test sources; verify `__zom_drop_owned_panic_info`
    remains unaffected and that RFC 0068 is updated in the same G4.3 change.
  - Update the vtable test expectations affected by G4.2:
    `tests/unittests/compiler/backend/llvm-super-vtable-test.cc`,
    `tests/unittests/compiler/backend/llvm-fat-pointer-test.cc`,
    `tests/unittests/compiler/lir/dyn-upcast-ir-test.cc`, and
    `tests/unittests/compiler/lir/extended-dyn-lir-test.cc`, plus the LIR
    module, verifier, mirroring, fat-pointer, and LLVM translation tests listed
    in Vtable layout.
- Lit tests and conformance:
  - Add source-level lit cases for object/union/dyn cleanup where the
    frontend admits them, and negative cases for untagged unions and optional
    object fields (ZOM4099), unsupported multi-behavior or open generic `dyn`,
    and non-trivial shared-constant erasure.
  - No parser grammar or AST change is introduced, so the five-way spec
    alignment suite must remain green with the updated type chapter text.
- Coverage:
  - The coverage criterion is line-level, not a source-text or approximate
    measure. Its fixed diff base is the commit recorded in
    `tests/coverage/implementation-series-base.txt`
    (`109947943519ec2d380a3e8d71813b40bc68bde5` at this review baseline),
    verified as an ancestor of the implementation commit. For each G4 phase
    commit, the changed set is the non-test `.cc` files under `compiler/` and
    non-test `.c` files under `runtime/` returned by
    `git diff --name-only --diff-filter=AM <base> -- compiler runtime`, minus
    entries listed in `tests/coverage/ownership-exemptions.json`. For each
    non-exempt changed file, the denominator is the count of executable line
    records reported by LLVM coverage (`lineCount`/`DA` records after
    `scripts/check-coverage-lcov.py` normalization for runtime C files in
    `build-coverage/coverage/coverage.lcov`, and the corresponding
    `report.json` `lineCount` records for compiler files in
    `build-coverage/coverage/ownership/report.json`); the numerator is the
    count of those executable lines with a nonzero hit count (`coveredLines`
    or `DA` hit count greater than zero). Non-executable, blank, comment,
    header, generated, and excluded lines are not in the denominator.
  - Every non-exempt changed compiler or runtime implementation file, and the
    aggregate over all of them, must reach at least 75.00 percent line coverage
    under that denominator for the RFC 0069 phase, in addition to the existing
    repository floor and baseline non-regression checks in
    `scripts/check-ownership-coverage.py`. The G4 implementation extends the
    coverage checker to report and enforce this line-level runtime-file
    aggregate and per-file ratio; files compiled only with the LLVM backend
    remain covered in the Linux LLVM job with the same denominator from its
    LCOV report and are listed in `tests/coverage/ownership-exemptions.json`
    only with a documented reason. A changed file with zero executable lines is
    reported as invalid or exempt, never counted as passing by vacuity.
- Generated files and format:
  - Regenerate any canonical signature-facts oracles affected by the new
    marker subject and step tags; run `python3 scripts/check-rfc.py`,
    `python3 scripts/check-english-only.py --check`,
    `python3 scripts/check-diff-hygiene.py --check`,
    `python3 scripts/check-no-internal-versioning.py --check`,
    `scripts/run-repo-lint.sh`, and `python3 scripts/check-format.py` on the
    frozen commits.

## Open Questions

- Non-blocking follow-up: owner ir-backend; tracking destination `docs/rfc/tracking/0069-all-shape-non-unwind-drop-glue-and-runtime-abi-review.md#follow-up-tracker`. Per-local disambiguation of a union value type that carries multiple `(valueType, successType)` error-union roles in one module; G4.1 resolves tags only through module-unique `errorUnionSuccesses` and fails closed on missing or multiple roles, with `FunctionLowerer::resolveLocalCarriers`/`localSuccesses` disambiguation deferred.
- Non-blocking follow-up: owner ir-backend; tracking destination `docs/rfc/tracking/0069-all-shape-non-unwind-drop-glue-and-runtime-abi-review.md#follow-up-tracker`. The target layout for 32-bit pointers and alignment of the u64 marker bitmap is unspecified for a 32-bit target; G4 admits only the existing 64-bit Linux and macOS targets, and a 32-bit contract must be frozen before enabling such a target.
- Non-blocking follow-up: owner runtime-memory; tracking destination `docs/rfc/tracking/0069-all-shape-non-unwind-drop-glue-and-runtime-abi-review.md#follow-up-tracker`. Cross-scope or heap-boxed owned `dyn` values with non-trivial drop glue need per-value owned payload storage; whether that storage is a G1 heap allocation, an inline carrier extension, or another representation remains unresolved, and these erasures fail closed until a separate RFC decides it.
- Non-blocking follow-up: owner ir-backend; tracking destination `docs/rfc/tracking/0069-all-shape-non-unwind-drop-glue-and-runtime-abi-review.md#follow-up-tracker`. If cross-module or FFI `dyn` values later require shared vtable or thunk visibility, the module-local internal-linkage thunk contract must be revisited with a separate ABI decision.

## Status History

| Date | Status | Notes |
|---|---|---|
| 2026-12-23 | DRAFT | Initial formal RFC draft for all-shape non-unwind drop glue and runtime drop ABI; approvers intentionally empty. |
| 2026-12-23 | REVIEW | Round 1 findings B69-1, B69-2, M69-1, M69-2, M69-3, M69-4, M69-5, m69-1, and m69-2 addressed; Round 2 findings B69-1, B69-2, M69-1, M69-2, M69-3, M69-4, M69-5, M69-6, M69-7, M69-8, m69-3, and m69-4 addressed; Round 3 verified six findings closed and returned B69-1, B69-2, M69-1, M69-2, M69-4, M69-5, M69-6, m69-4, and review-bookkeeping items; Round 4 revision addresses full closed `InterfaceInstanceId` vtable keys and verifier-owned typed provenance, ownership place/payload-slot generation separation and first-stage rejection, cast-specific obligation preservation and complete aggregate fold, checked marker proof producer/publication binding, verified writable storage/alignment and overlapping live payloads, object initialization-order exception and actual initialized-set cleanup, non-contiguous `__zom_drop` test fixture spelling, baseline implemented-status history, and consistent m69-3/m69-4 labels; pending independent Round 4 owner review. |
| 2026-12-23 | REVIEW | Round 5 read-only re-review confirmed eight remaining items and this revision closes them: B69-1 keeps ordinary function-pointer `IndirectCall` on the existing signature path while restricting `FunctionSlot` source checks to virtual dispatch/dynamic drop, adds deterministic initialization plus paired payload/vtable load proof, and authenticates `SemanticTypeId` through the module `SemanticTypeStore` context; B69-2 makes `SharedConstant` require both compile-time constant materializability and a recursive zero-obligation closure (excluding nested existential and Linear obligations) and keeps runtime-computed drop-trivial values on per-generation local slots with replacement rebinding; M69-1 defines the closed legal cast class-transfer rules, retains every aggregate sub-obligation absent outer `deinit` coverage, and binds each drop thunk semantically to the concrete cleanup recipe; M69-2 separates target-independent `CheckedMarkerDecisionSet` publication in checker/HIR from LIR target `MachineLayout`/bitmap assembly and fixes the three-state Positive/Negative/Unsatisfied bit rule; M69-4 separates direct receiver from erased payload address roles and unifies the shared-sentinel boundary with independent slots or fail closed for coexisting instances; M69-5 makes non-contiguous fixture spelling the sole `__zom_drop` test rule and removes the literal-exemption track; M69-6 explicitly amends Chapter 14:150 to reverse canonical key order over the actual initialized field set with differing-order and non-prefix regression coverage; m69-4 corrects the baseline marker vector to the implemented six subjects including Union and distinguishes the `45ec8bfe` bare-union signature rejection from the missing cleanup branches; pending independent Round 5 owner review. |
| 2026-12-24 | REVIEW | Round 6 closes the remaining Round 5 re-review findings: B69-1 propagates `PairOrigin` from initialized existential paired loads through `VtableSlotLoad` results to call sites, requires exact call-site/role matching and same-pair receiver `arg0`, forbids `Ancestor` slots as callees, and requires every `superVtableOrdinals[k]` target to share the child's canonical concrete source type; B69-2 removes the `SharedConstant` payload-slot contradiction by storage-class per-generation verification, forbids runtime-computed drop-trivial values such as `Second { tag }` from `SharedConstant`, and locks slotless positive and `SharedConstant`-rejection negative tests; M69-1 decouples root classification from descendant retention including error-union active branches, distinguishes concrete marker decisions from interface-required static existential markers with the closed legal static-weakening transfer table, and keys each `DropRecipeBinding` by `(concreteSourceTypeId, principalInterfaceId)`/`vtableOrdinal`; M69-4 deletes the shared writable global sentinel and derives erased payload writability from the union of concrete `deinit` and interface/ancestor dynamic receivers; m69-4 records the PR #102 six-subject codec and union cleanup branches as baseline acceptance invariants; pending independent Round 6 owner review. |
| 2026-12-24 | REVIEW | Round 7 closes the Round 6 re-review findings: B69-1 adds construction-time payload/vtable concrete-type equality proof; B69-2 makes the LIR backstop storage-class aware with a slotless `SharedConstant` positive; M69-1 aligns the fold, static `None`/`LinearOnly`, `validDropAction`, cast static-weakening, and test language; M69-4 applies the exact immutable/address-unobservable read-only exception to the four remaining overlap clauses; m69-4 rewrites implementation plan steps 2-3 as baseline `8b9b167c` PR #102 regression invariants and refreshes tracker records, anchors, and Proposal SHA-256; pending independent Round 7 owner review. |
| 2026-12-24 | REVIEW | Round 8 closes the remaining Round 7 re-review items: B69-1 distinguishes local `PairOrigin` construction (concrete payload/vtable source-type equality) from cross-call/return authenticated `AbiPairOrigin{I}` handoff with zero-vtable passthrough positive and recombination negatives; M69-1 aligns the static `None` table row, structural `LinearOnly` action-free root, ownership-overlay validDropAction, and DynUpcast static-weakening tests with concrete/descendant obligation retention; M69-4 applies the exact immutable and strictly address-unobservable read-only exception uniformly to all five remaining sibling/instance-identity clauses and tests; tracker updated with Round 7 re-review, Round 8 revision, re-derived anchors, and refreshed Proposal SHA-256; pending independent Round 8 owner review. |
| 2026-12-24 | REVIEW | Round 9 closes the remaining Round 8 re-review items: B69-1 defines the two legal local `PairOrigin` construction paths (concrete `DynErase`/static `VtableAddr`-backed construction proving payload/vtable concrete-type equality, and receiver-side recomposition/upcast from an authenticated source pair using same-source data plus a same-origin `Ancestor` slot load or same-principal reused vtable with no module vtable or concrete-type resolution) and adds the unknown-concrete receiver-side upcast positive and cross-pair negatives; M69-1 distinguishes root own direct action from retained descendant/error-union active-branch obligations in the static `None` row, fold, `validDropAction`, and tests, qualifies declared `deinit` field suppression by the authoritative whole-aggregate coverage proof in the shape table, and adds same-principal static-marker weakening to the closed cast table with reuse of the original vtable and positive/negative coverage; M69-4 applies the exact immutable and strictly address-unobservable read-only ZST exception to the fixed-array shape-table row while keeping all other coexisting elements independent or fail-closed; tracker corrects the Round 7 `m69-6` historical attribution, adds Round 8 re-review and Round 9 revision records, keeps all seven Round 9 owner verdict cells PENDING, and refreshes anchors and Proposal SHA-256; pending independent Round 9 owner review. |
| 2026-12-24 | REVIEW | Round 10 closes the remaining Round 9 re-review items: B69-1 separates strict-ancestor upcasts (`targetPrincipal != sourcePrincipal`) from same-principal static weakening, restricting constant ancestor slot loads to strict-ancestor upcasts and cross-referencing same-principal static weakening that reuses the original source vtable with zero `VtableSlotLoad` and no module vtable; M69-1 distinguishes the underlying concrete obligation, reused vtable, and drop thunk slot from the destination-static-view-driven logical drop action, including the owned-existential static cleanup action, updates the owned-existential, cast table, cast route, and Test Plan assertions, and qualifies every declared `deinit` descendant-suppression statement by the authoritative whole-aggregate coverage proof in the guide-level explanation, value-shape table, drop thunk body, and G3 landing-pad wording; at frozen `cd91c876` the owned-existential static cleanup paragraph (frozen `cd91c876` lines 439-445) and Test Plan wording (frozen `cd91c876` lines 3084-3089) still used mixed empty-slot and no-op-slot phrasing rather than the later callable non-null encoding unification; m69-6 corrects the Round 8 re-review attribution and T69 Round 8/9 historical records, narrows the chained-upcast baseline description to receiver functions with unknown concrete type, and adds Round 9 re-review and Round 10 revision records with all seven Round 10 owner verdict cells `PENDING`; pending independent Round 10 owner review. |
| 2026-12-24 | REVIEW | Round 11 closes the remaining Round 10 re-review items: M69-1 unifies every drop slot encoding as a callable non-null drop thunk (a callable non-null no-op drop thunk for drop-trivial concrete values, callable through the non-null indirect-call ABI; null or sentinel drop slots are rejected) across the owned-existential, cast table, static-weakening, cast-route, implementation-plan, and Test Plan clauses, adds the null/sentinel drop-slot rejection negative, and limits `DropRecipeBinding` selection of `declaredDeinitTarget` to the verified authoritative whole-aggregate cleanup recipe with structural fallback retaining every child obligation; m69-6 narrows the `dyn-upcast-ir-test.cc:236-253` description to unknown concrete type in receiving parameter functions with a five-vtable baseline module and zero module vtables only at `:187-204`, corrects the Round 9 historical paragraph to cite frozen `32bf112a` original line numbers without slot-encoding details, and adds Round 10 re-review and Round 11 revision records with all seven Round 11 owner verdict cells `PENDING`; pending independent Round 11 owner review. |
| 2026-12-24 | REVIEW | Round 12 closes the remaining Round 11 re-review items: M69-1 states that each drop-trivial concrete type identity has its own independent callable non-null internal no-op drop thunk, limits reuse to multiple interface vtables or same-principal weakening views of that same concrete type identity, rejects cross-concrete sharing or reuse of any drop thunk (including a no-op thunk) in the LIR module verifier, and adds the two-distinct-type independent-thunk positive plus cross-concrete reuse negative; m69-6 corrects the Round 10 revision record to cite the current DynUpcast row and honestly record frozen `cd91c876` mixed drop-slot encoding, and adds Round 11 re-review and Round 12 revision records with all seven Round 12 owner verdict cells `PENDING`; pending independent Round 12 owner review. |
| 2026-12-24 | REVIEW | Round 13 closes the remaining Round 12 re-review item: m69-6 corrects the RFC 0069 Round 10 Status History row to record frozen `cd91c876` actual content (strict-ancestor/same-principal upcast separation, owned-existential static cleanup action with then mixed empty-slot and no-op-slot wording at frozen `cd91c876` lines 439-445, authoritative whole-aggregate `deinit` coverage in guide/table/thunk/G3, and T69 Round 8/9 corrections) without backfilling later slot encoding; at frozen `fa90d67c` that row had also mislabeled frozen `cd91c876` line 3326 as Test Plan wording even though frozen `cd91c876` line 3326 is the frozen Round 10 Status History row, while the actual frozen Test Plan evidence is at frozen `cd91c876` lines 3084-3089 (corrected in Round 14); the tracker corrects T69:603-608 Round 7 historical anchors to frozen `5881e862` original lines 1550-1567 and 1579-1593 (noting the later authenticated `AbiPairOrigin` handoff at current `R69:1730-1737`), audits all Round 1-12 historical `R69` references so evolved clauses cite frozen commit lines, adds Round 12 re-review and Round 13 revision records with all seven Round 13 owner verdict cells `PENDING`; pending independent Round 13 owner review. |
| 2026-12-24 | REVIEW | Round 14 leaves every RFC 0069 normative line before Status History unchanged and corrects the frozen `cd91c876` chapter attribution: the Round 10 Status History row now cites frozen `cd91c876` lines 3084-3089 for the actual frozen Test Plan wording instead of frozen `cd91c876` line 3326, which is the frozen Round 10 Status History row and not Test Plan wording; the Round 13 Status History row records that frozen `fa90d67c` had mislabeled frozen `cd91c876` line 3326 and that Round 14 corrected it to frozen `cd91c876` lines 3084-3089; the tracker applies the same frozen chapter attribution throughout and adds the Round 13 independent re-review and Round 14 revision records with all seven Round 14 owner verdict cells `PENDING`; pending independent Round 14 owner review. |
| 2026-12-24 | ACCEPTED | Round 14 independent read-only final review of frozen commit `472be616a3112b4355ea212e6e3a97447b5e01d1` returned APPROVE from all seven required owners (`binder-checker`, `concurrency`, `error-system`, `ir-backend`, `runtime-memory`, `spec-audit`, `verification`), closing `m69-6` with no open findings; combined with RFC 0068's 5/5 APPROVE, the Round 14 final result is 12/12 APPROVE (GO). Accepted on 2026-12-24; `approvers` lists all seven required owners and `decision` points to the Decision Record in the review tracker. The non-normative status meta-narration in `## Summary` is aligned to `ACCEPTED`, all seven required owners approved, and `decision` pointing to the tracking document `#decision-record`; every normative clause from `## Motivation` through `## Open Questions` remains byte-identical and line-number-identical to `472be616a3112b4355ea212e6e3a97447b5e01d1`. |
