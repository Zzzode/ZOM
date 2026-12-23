---
rfc: 69
title: All-Shape Non-Unwind Drop Glue And Runtime Drop ABI
type: runtime
status: DRAFT
author: ZOM Compiler Team
review-manager: rfc
required-owners: [binder-checker, concurrency, error-system, ir-backend, runtime-memory, spec-audit, verification]
approvers: []
created: 2026-12-23
updated: 2026-12-23
area: runtime
requires: [6, 7, 21, 43, 46, 52, 63, 64, 68]
supersedes: []
superseded-by: []
discussion: TBD
decision: TBD
implementation: TBD
tracking-issue: TBD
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
source-level `new`/`delete` lowering are explicitly outside this RFC. The draft
is `DRAFT` with empty `approvers`; discussion, decision, implementation, and
tracking links remain `TBD` until formal review.

## Motivation

ZOM specifies deterministic ownership-based cleanup on every normal exit
([Chapter 14](../../spec/chapters/14-memory-management.md)). The compiler has
three connected mechanisms: the marker proof engine in
`compiler/checker/body/marker-proof.cc`, the logical drop plan in
`compiler/ownership/overlay/overlay-drop-plan.cc` and the ownership event
overlay, and native drop lowering in `compiler/lir/lir-drop-lowerer.cc` plus
`compiler/lir/lir-module-lowerer.cc`. Those mechanisms already cover the
common shapes, but the shape coverage is incomplete in ways that can produce a
silent missed drop or a fail-closed gap:

- `marker-proof.cc` proves structural markers for `ObjectTypeData`, but the
  cleanup discovery path does not close object fields: `hasDropComponent`
  traverses only `TupleTypeData`, `FixedArrayTypeData`, and `NominalTypeData`;
  `storedFieldProjections` in `overlay-drop-plan.cc` has no object branch;
  and `HirBuildContext::scopedDropTypes` in
  `compiler/hir/build/recursive-hir-destructors.cc` traverses the same three
  shapes only. `MarkerProofEngine::ownedStructure` is nominal-only by design
  (`OwnedStructure::Field` carries a `DefId` and a `SemanticTypeId`, while
  `ObjectTypeData` fields are positional and have no `DefId`), so object
  closure must not be routed through `ownedStructure`. Because no object
  child components are discovered and `foldProjectionTree` only attaches a
  `LogicalDropBuiltinAction` in its `Linear+`/non-`Copy` case when
  `childComponents` is non-empty, an object carrying cleanup components folds
  to an action-free component with `nativeDrop` false. `nativeDropActions`
  emits no `NativeDropAction`, `expandBuiltin` is never called for that
  object, and object fields with declared `deinit` or nested cleanup
  obligations are skipped without a diagnostic. Optional object fields have no
  verified native carrier and need an explicit HIR rejection so they cannot
  reach drop lowering with unverified storage.
- `UnionTypeData` has a canonical tagged carrier only through the error-union
  role machinery in `compiler/lir/lir-error-lowering.cc`: tag zero is the
  success component and tags `1..n` are residuals in canonical key order.
  A union value type can carry multiple `(valueType, successType)` roles in
  one module; `FunctionLowerer::resolveLocalCarriers` resolves the role of
  each local into `localSuccesses`, while `ModuleLowerer::carrierFor` only
  resolves a unique module-wide role. `marker-proof.cc` has no union
  structural branch, and `hasDropComponent`, `storedFieldProjections`,
  `validDropField`, and `scopedDropTypes` have no union branch. The current
  `expandBuiltin` final `else if` does not accept an unhandled root as a leaf:
  it returns `false` for any remaining root type
  (`id == drop.place.resultType()`) and for any remaining nested type whose
  tag is not `Primitive`, `Reference`, `RawPointer`, or `Function`; only
  non-root leaf types fall through. The silent defect is earlier, in discovery
  and projection: union alternatives receive no positional field projections,
  so `expandBuiltin` has no union branch and active tagged payloads are not
  cleaned up; a hand-built builtin union drop reaches the fail-closed final
  check, and an untagged union is not rejected with an explicit diagnostic.
- `LogicalDropDynamicAction` is declared in
  `compiler/ownership/overlay/ownership-event-overlay.h`, accepted by
  `validDropAction`, and compared in `compiler/ownership/facts/resources.cc`,
  but `overlay-drop-plan.cc` never produces it. `nativeDropActions` in
  `tools/zomc/zomc-native.cc` returns failure for any action that is not
  declared or builtin, `lir::NativeDropTarget` has no dynamic alternative,
  and `lir::Vtable` stores only method indices and ancestor vtable ordinals.
  Chapter 3 defines a two-word `dyn` carrier and a final
  `drop_in_place(*mut ())` slot with three prefix words, but the current LIR
  and LLVM vtable emission do not materialize that layout.
- `runtime/drop.c` defines `__zom_drop(void*)` as an empty no-op. No
  production compiler lowering emits a call to it: declared destructors lower
  to module callables and builtin drops expand structurally. It remains one of
  the ten symbols in the closed LIR runtime domain in
  `compiler/lir/verify/lir-verifier.cc`, is linked into the runtime archive by
  `runtime/CMakeLists.txt`, is required by the coverage validator
  `scripts/check-coverage-lcov.py`, and is called directly only by runtime
  tests. Leaving a dead no-op symbol in the runtime ABI contradicts the rule
  to remove unused surface and makes the runtime drop contract ambiguous.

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
- Close G4.1 for `ObjectTypeData` with reverse declaration traversal shared by
  `hasDropComponent`, drop-plan field projection, overlay validation, HIR
  destructor-scope discovery, and LIR expansion, without changing the
  nominal-only `MarkerProofEngine::ownedStructure` shape.
- Close G4.1 for `UnionTypeData` and error unions with tagged active-payload
  cleanup through canonical alternative positional projections and per-tag LIR
  guards, module-unique error-union role resolution with explicit fail-closed
  handling for missing or multi-role layouts, and optional-object HIR rejection
  with ZOM4099.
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
  matrix versus the Linux LLVM backend job, a 75 percent incremental line
  coverage requirement for changed non-LLVM sources, and direct runtime C ABI
  testing.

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

A declared `deinit` body is the maximal cleanup action for a type. When a
nominal or class value declares `deinit`, the compiler calls it once and does
not also drop its fields. Otherwise cleanup follows the stored fields in
reverse declaration order:

```zom
struct Parcel { mut value: i32, deinit() { this.value = 0; } }
struct Owner { first: Parcel, second: Parcel }
```

An `Owner` value drops `second`, then `first`, because no `Owner` `deinit`
exists. If `Owner` declares `deinit`, only that body runs. Partial
initialization drops only the initialized prefix in reverse order. An enum or
error union drops only the payload of the active variant or tag; inactive
payloads are never touched. A structural object drops its required fields in
reverse field order. A tuple, including a closure capture tuple, drops its
elements in reverse element order, and a fixed array drops its elements in
reverse index order up to the current 64-element limit.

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
   `NativeDeclaredDrop` suppresses all descendant components. A structural
   cleanup action is `LogicalDropBuiltinAction` or `NativeBuiltinDrop` and
   walks stored components in reverse declaration order.
4. An aggregate cleanup runs children before the parent. Components are
   contiguous in cleanup order (`declarationOrdinal` 0 is first), and no
   component may be both an ancestor and a descendant of another component.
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
| 5 | Nominal struct | `NominalTypeData` with `DefinitionKind::Struct` | Baseline | If one `deinit` member exists, call it as the maximal action and suppress fields. Otherwise drop stored fields in reverse declaration order using projected field paths. Zero-sized fields occupy no storage. |
| 6 | Nominal enum | `NominalTypeData` with `DefinitionKind::Enum` | Baseline | Tagged layout has an i32 tag at physical field zero and payload fields after it. Drop only the active variant's payload, guarded by `SwitchInt`/`Downcast` variant checks; variants sharing a physical payload slot remain guarded by the active tag. A declared nominal destructor is maximal if admitted. |
| 7 | Nominal class | `NominalTypeData` with `DefinitionKind::Class` | Baseline | A class reference value does not own its instance fields inline; structural field cleanup is skipped. A declared `deinit` is still the maximal action when present. Instance release and deallocation are outside this RFC. |
| 8 | Tuple and closure capture tuple | `TupleTypeData` | Baseline | Drop elements in reverse element order. Closure environments are tuples (`HirClosureVerifier` reads `TupleTypeData`; `recursive-hir-closures.cc` interns the capture tuple). `Move` captures drop normally; `Copy` captures are trivial; `SharedReference` and `MutableReference` captures do not drop referents. |
| 9 | Fixed array | `FixedArrayTypeData` with `length <= 64` | Baseline | If the element is unit, no storage and no cleanup. Otherwise drop elements in reverse index order. A length above `kMaxNativeFixedArrayLength` (64) fails closed in `carrier`/`expandBuiltin`; a zero-length array is unit. |
| 10 | Structural object | `ObjectTypeData` | G4.1 | Reject non-`Required` fields for value carriers. HIR rejects optional object fields recursively for parameters, returns, and nested containers with ZOM4099 (`containsOptionalObjectSemanticType`, `supportsValueType`). Discover cleanup components through `hasDropComponent` and `scopedDropTypes`, project stored fields in declaration order with variantless positional indices, validate them in `validDropField` and `verifyMirStructure`, and drop in reverse declaration order. Object closure is shared by marker-proof drop-component discovery, drop-plan projection, overlay validation, HIR destructor-scope traversal, and LIR expansion; `ownedStructure` stays nominal-only. |
| 11 | Union and error union | `UnionTypeData` | G4.1 | Only a tagged error-union layout is admitted: i32 tag with zero for success and `1..n` for residuals in canonical key order, followed by one payload field per alternative. The drop plan projects each alternative in canonical order as a variantless positional field, reusing the tagged-aggregate fold and validation of nominal enums. Lowering resolves each alternative tag through `ModuleLowerer::unionAlternativeTag`, which requires a unique recorded error-union success role, and emits an i32 tag `SwitchInt` guard for every active alternative step; payload offsets resolve through `ModuleLowerer::extractionIndex` to `record.payloadFields[tag]`, and zero-sized payloads are skipped. Missing or multi-role tagged layouts fail closed with `zc::none`; a bare untagged union fails in HIR with ZOM4099 and in `expandBuiltin`. Per-local multi-role disambiguation through `FunctionLowerer::localSuccesses` is a non-blocking follow-up. |
| 12 | Owned existential (`dyn`) | `ExistentialTypeData` | G4.2 | Carrier is `{ data: ptr(0), vtable: ptr(0) }`. An owned, non-Copy/Linear value receives `LogicalDropDynamicAction` and calls the vtable's final drop-glue slot at canonical index `M + A` with the data pointer. A Copy existential without a Linear obligation has no action. `&dyn`, `&mut dyn`, and raw pointers to `dyn` are non-owning and never emit this action. |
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

The existing marker proof already has an `ObjectTypeData` branch in
`marker-proof.cc` (`MarkerStructuralSubject::Object` and
`ObjectFieldStep`). The gap is in cleanup discovery and projection, not in
`MarkerProofEngine::ownedStructure`:

1. **Keep `ownedStructure` nominal-only and fix `hasDropComponent`.**
   `OwnedStructure` is the nominal struct/enum descriptor:
   `OwnedStructure::Field` is `{ DefId definition, SemanticTypeId type,
   uint32_t payloadIndex }`, and `SemanticIdentifier` is not a field-marker
   representation in this structure. `ownedStructure` returns an empty
   `OwnedStructure` for every non-nominal type, including `ObjectTypeData`.
   Object fields carry no `DefId` and cannot populate `OwnedStructure::Field`;
   do not add an object branch to `ownedStructure`. Instead extend
   `MarkerProofEngine::hasDropComponent` in `marker-proof.cc`, which currently
   traverses only `TupleTypeData`,
   `FixedArrayTypeData`, and `NominalTypeData`. Add an `ObjectTypeData` branch
   that iterates `fields` in declaration order and enqueues each field type,
   accepting only `Required` fields and returning `zc::none` (fail-closed) for
   an `Optional` field. Add a `UnionTypeData` branch that iterates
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
   type, and the `UnionTypeData` branch enqueues every alternative in
   canonical order, then the walk continues without requiring a nominal
   definition. This keeps destructor receiver and nested nominal-definition
   discovery consistent with `hasDropComponent` and prevents object or union
   fields from disappearing from HIR scoping; optional object fields are
   already rejected at the HIR boundary described in item 8.
5. **Accurate drop-plan action condition.** The actual `foldProjectionTree`
   rule in `overlay-drop-plan.cc` is: a direct declared deinit maximal case
   suppresses children; a `Linear+`/`Copy+` root emits an action-free
   component when all immediate children are `Copy+`; a `Linear+`/`Copy-`
   root emits a `LogicalDropBuiltinAction` only when `childComponents` is
   non-empty; a `Linear-` root retains child components, and only when none
   exist does a `Copy+` node emit nothing while a `Copy-` node emits one
   action-free component. Object and union cleanup therefore rely on the
   fixed field-projection and `hasDropComponent` discovery so their children
   are present for the existing four-branch fold; no union-specific bypass or
   direct-action marker is added to `ProjectionQueryNode` or
   `foldProjectionTree`. Inactive union alternatives are skipped at lowering
   by the tag guards described under the union closure section.
6. **LIR expansion and existing fail-closed final check.**
   `ModuleLowerer::expandBuiltin` in `lir-drop-lowerer.cc` already has
   explicit good cases for `TupleTypeData`, `FixedArrayTypeData`, and
   `NominalTypeData`. Add an `ObjectTypeData` branch that pushes fields in
   declaration order and pops them in reverse, reusing `orderedFieldIndex`
   and the object support in `carrierFor`. Do not change the semantics of the
   final `else if`: it returns `false` when `id == drop.place.resultType()`
   for any remaining root type and when any remaining non-root type has a tag
   other than `Primitive`, `Reference`, `RawPointer`, or `Function`; only
   non-root leaf types fall through. G4 preserves this fail-closed guard.
   `SliceTypeData` and `DynamicArrayTypeData` are not admitted drop targets;
   `UnionTypeData` uses the tagged branch below, checking `carrier(id)` and
   `unionAlternativeTag(id, alternatives[i])` before pushing the canonical
   alternative positional projections; `ExistentialTypeData` uses the dynamic
   branch below.
7. **Deterministic order and partial initialization.** Object field order is
   exactly the stored vector order. Drop flags track positional field places
   through the existing `containsDropPlace`/`sameDropPlace` matchers, which
   compare `PositionalField` index and type. A partially initialized object
   drops the initialized prefix in reverse declaration order per Chapter 14.
8. **Optional object HIR rejection.** `containsOptionalObjectSemanticType`
   in `compiler/hir/hir-internal.{h,cc}` walks a semantic type transitively
   through `ObjectTypeData` fields, `TupleTypeData` elements,
   `FixedArrayTypeData` element, and `UnionTypeData` alternatives and returns
   true when any `ObjectTypeData` has a non-`Required` field.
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

**Marker structural proof.** Add union structural derivation to the marker
system without changing the Linear policy model:

- Add `Union = 0x06` to both closed structural-subject enums:
  `CoreMarkerStructuralSubject` in `compiler/type/core-distribution.h` and
  `MarkerStructuralSubject` in `compiler/checker/facts/signature-facts.h`.
  Add Union to the structural-subject vector in
  `initialCoreMarkerPolicyTemplate()` in `compiler/type/core-distribution.cc`
  (the initial vector currently has five entries, so its size changes to
  six). The core template has only `Copy` and `Send` structural policy
  entries; `Sync` is derived from `Send` by `marker-authority.cc`, and
  `marker-authority.cc` rejects any policy entry whose role is not `Copy` or
  `Send`. Adding Union to that template lets Copy and Send (and thus Sync)
  propagate structurally through unions. There is no Linear structural policy
  entry, and this RFC does not add one: Linear remains explicit-impl-only, so
  a union is never inferred Linear solely from its alternatives.
- Update the policy codec and validators in `signature-facts.cc` and
  `signature-impl-source.cc` so the new subject tag is accepted at the end of
  the sorted closed set. Update `isStructuralSubject` in
  `core-distribution.{h,cc}`, the `MarkerStructuralSubject` encode/decode
  range checks (including the `isKnownEnum` bounds in `signature-facts.cc`),
  the marker-authority policy conversion, and the core-distribution unit
  tests.
- Add a union alternative step to `MarkerComponentStep` with canonical codec
  tag `0x07` and payload `{ uint32_t index }` (the index into the canonical
  `UnionTypeData.alternatives` vector). Add the `Union` branch to
  `builtinMarker` in `signature-impl-source.cc`, and update step clone,
  validation, and canonical record encoding in `signature-fact-records.cc`.
  Update the marker-proof structural oracle tests for the new subject and
  step. Copy/Send propagation through both branches visits every field or
  alternative in canonical order; presence validation for optional object
  fields is enforced at the HIR boundary (item 8) and in carrier and drop
  validation.
- In `marker-proof.cc` structural resolution, add a `UnionTypeData` branch: a
  union is marker-positive iff every alternative is marker-positive, with
  evidence emitted in canonical alternative order. An unsatisfied or negative
  alternative yields no positive structural proof, and an unresolvable union
  fails closed. Extending Copy/Send derivation through this branch does not
  make Linear structural.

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
  ordinary child loop. `foldProjectionTree` reuses the existing four-branch
  logic without a union-specific bypass: a declared deinitializer emits a
  maximal component, `Linear+`/`Copy+` emits an action-free root,
  `Linear+`/`Copy-` emits a `LogicalDropBuiltinAction` when the folded child
  list is non-empty, and `Linear-` retains non-empty child components or emits
  an action-free component for a non-`Copy` leaf. Inactive alternatives are
  never addressed at lowering because each alternative child keeps its union
  positional projection and the LIR lowerer emits a tag guard for every such
  step.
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
reverse declaration order rules. `ResolvedDrop` needs no new role field: the
LIR lowerer carries the tag guard in the projected place path and resolves the
module-unique role at guard emission and extraction. This keeps the change
scoped to the ownership overlay, built MIR validation, LIR lowering, and the
checker marker schema.

### G4.2 Dynamic Dispatch For Owned `dyn`

**Owned versus non-owning `dyn`.** A `ReferenceTypeData` whose referent is
`ExistentialTypeData` (`&dyn I` or `&mut dyn I`) is a non-owning borrow. Its
carrier is a reference; dropping it never drops the referent. A
`RawPointerTypeData` to an existential is likewise non-owning and never drops.
Only a direct `ExistentialTypeData` value has an owned carrier:

- layout: two words `{ data: ptr(0), vtable: ptr(0) }` as defined by
  `carrierFor` and Chapter 3; `size = 2 * ptr_size`, `align = ptr_align`;
- `data` points to the erased concrete value and is non-null for a well-formed
  value (zero-sized concrete erasure uses the existing module-private one-byte
  constant global);
- `vtable` points to a static immutable per-(concrete type, principal
  interface) table.

The drop-plan producer must not inspect through a reference or raw pointer to
an existential when looking for a dynamic drop action.

**Vtable layout.** Chapter 3 fixes the visible layout; G4.2 makes it exact for
LIR and LLVM while preserving the existing opaque-table behavior where it is
sound:

- The `vtable` pointer in the fat pointer points to slot zero of the table.
  Three prefix words precede slot zero at negative offsets:
  `size: usize` at `-3 * ptr_size`, `align: usize` at `-2 * ptr_size`, and
  `marker_bitmap: u64` at `-1 * ptr_size` (using target data-layout alignment
  and padding). The prefix words describe the erased concrete layout and the
  verified marker bits; marker bits are assigned in canonical definition key
  order over the closed marker interfaces, least significant bit first.
- The current `lir::Vtable` stores the module ordinal, interface and
  implementation identities, zero-based method indices in `functionIndices`,
  and one-based ancestor-table ordinals in `superVtableOrdinals`. LLVM emits a
  plain pointer array of size `functionIndices.size() +
  superVtableOrdinals.size()`, and `VtableAddr` points at slot zero with no
  prefix words. `vtable(source, principal)` has an opaque path for `!complete`:
  when no dispatch interface and no local upcast reader is required, it clears
  `entries` and permits an empty method table; `needsSuperVtables` is true only
  when `upcastSources` contains the principal. G4.2 must make the drop slot
  independent of those local-use variations without making an opaque table
  dispatchable or shortening its layout.
- For a principal interface and its closed interface hierarchy, let `M` be the
  total number of method slots in principal-then-ancestor order (the order
  used by `vtableLayout`, `methodSlot`, and `vtableMethod`), and let `A` be
  the number of strict ancestor interfaces in that closed hierarchy. The
  canonical slot array is:
  - `vtable[0 .. M-1]`: method slots, each a pointer to a module function;
  - `vtable[M .. M+A-1]`: ancestor vtable pointer slots in the same strict
    ancestor order (matching `upcastSlot` indices);
  - `vtable[M+A]`: the final drop-glue slot, whose value has the drop thunk
    signature below.
- `M` and `A` are properties of the principal and its closed hierarchy, not of
  a particular module's use sites. Extend `lir::Vtable` with explicit
  `methodSlotCount`, `ancestorSlotCount`, and `dropThunkFunction` metadata so
  every emitted table has exactly `M + A + 1` pointer slots after the three
  prefix words. The canonical layout reserves all `A` ancestor pointer slots
  and initializes them from ancestor tables built from the closed hierarchy;
  `needsSuperVtables` no longer decides whether those slots exist, only
  whether a local reader exists.
- Resolve the current `!complete` clearing behavior explicitly. An incomplete
  opaque table that has no local dispatch or upcast requirement remains
  allowed, and its unavailable method entries are emitted as null pointer
  placeholders rather than omitted, so the preceding prefix, `A` ancestor
  pointer slots, and the drop pointer at `M + A` stay at fixed offsets. If an
  incomplete table has a required dispatch or upcast reader, or if an ancestor
  table needed for an ancestor pointer cannot be built, lowering fails closed
  instead of emitting a shorter or partially shaped table. Opacity never
  authorizes dispatching an unknown method, and the drop thunk is emitted for
  the concrete type even when method entries are placeholders.
- Upcast remains zero-allocation and zero-copy: the data pointer is unchanged
  and only the vtable pointer is selected from the constant ancestor slot at
  index `M + (k - 1)` (or an equivalent compile-time constant target
  adjustment). The drop slot remains reachable at `M + A` in the target
  table, and a `DynUpcast` cast route preserves the dynamic drop action.

**Drop thunk signature and contract.** The final slot stores a pointer to one
module-local drop thunk with signature:

```text
void drop_thunk(void* data)
```

The signature is a C-compatible, non-variadic call with one address-space-zero
pointer parameter and unit return. The thunk is an internal-linkage module
function with a safe ASCII symbol outside the reserved `__zom_` domain (for
example `zom.drop.thunk.<ordinal>`) and identity independent of interface
names. Its body:

- invokes the concrete type's static drop glue on the pointed-to value: the
  maximal declared `deinit` when present, otherwise structured builtin
  cleanup in reverse field order, recursively including nested shape rules
  from this RFC;
- passes the data pointer as the receiver address when the declared
  destructor's first parameter is a reference to the owner type (matching the
  existing `lowerDrop` receiver rule), and otherwise calls the destructor with
  no receiver argument;
- does not free the payload storage and does not call any runtime drop or
  deallocation symbol;
- may share one no-op thunk for trivial concrete types and may share one thunk
  per concrete type across multiple interface vtables;
- assumes a non-null pointer for well-formed values; a zero-sized concrete type
  still has a non-null data address from the existing constant-global rule.

**LogicalDropDynamicAction producer contract.**

1. **Ownership overlay.** In `overlay-drop-plan.cc`, add direct dynamic action
   discovery for a component whose `valueType` is `ExistentialTypeData`:
   - resolve Copy and Linear decisions through the existing marker proof
     queries;
   - if Copy is positive and Linear is not positive, emit nothing;
   - otherwise (Copy not positive, or Linear positive) emit one maximal root
     component with `LogicalDropDynamicAction{existentialType=valueType}` and
     no descendant components;
   - require that the existential has a single principal and no additional
     interfaces for the G4.2 admitted slice. If the type is an open generic,
     multi-behavior, or otherwise unresolvable existential, fail closed rather
     than emitting an action that cannot be lowered;
   - `validDropAction` in `ownership-event-overlay.cc` must verify both
     `existentialType == componentType` and that the component type is
     `ExistentialTypeData`; a dynamic action on a reference, raw pointer,
     union, nominal, or Copy-positive component is `InvalidFact`.
   - The verified cast resource plan must preserve dynamic dispatch evidence:
     `DynErase` requires the exact selected impl and witness proof per RFC 0007
     and binds the result's drop action to the concrete source action;
     `DynUpcast` preserves the embedded payload and dynamic drop entry. A
     dynamic component without this evidence is invalid before ownership
     analysis.
2. **Verified executable MIR.** `drop-elaborated-mir.cc` already marks
   `nativeDrop` when a discharge component carries an action. Extend the
   discharge fixtures and verifiers so a dynamic action is preserved through
   logical drops, overwrite drops, return transfers, consuming-call transfers,
   and cast digest routes. A return or consuming call transfers the dynamic
   obligation rather than dropping it; normal exits execute it.
3. **Native action adapter.** Extend `lir::NativeDropTarget` in
   `compiler/lir/mir-to-lir.h` with `NativeDynamicDrop{existentialType}`.
   `nativeDropActions` in `tools/zomc/zomc-native.cc` maps
   `LogicalDropDynamicAction` to this target instead of returning failure.
   The existing failure for any unknown action remains. Mirror the branch in
   the test helper in `tests/unittests/compiler/lir/mir-to-lir-test.cc`.
4. **LIR validation and lowering.** `ModuleLowerer::resolveDrops` validates
   that a `NativeDynamicDrop` target matches the drop place's result type, is
   an `ExistentialTypeData` with a single-principal closed hierarchy, and has
   a computable drop slot index `M + A`. `lir-drop-lowerer.cc` lowers a
   dynamic drop as:
   - apply the existing `Open` drop-flag condition and enum/variant guards;
   - address the existential place, extract field zero (`data`) and field one
     (`vtable`) using the existing carrier layout;
   - load the drop slot pointer from the vtable with a `VtableSlotLoad` at the
     constant index `M + A`;
   - clear the place's drop flags before the call (matching declared and
     builtin drop behavior);
   - emit an indirect call with the data pointer as the single argument and
     unit result, continuing on the normal continuation block;
   - fail lowering with `InvalidMir`/`UnsupportedFeature` if the place is not
     an owned existential carrier or the vtable slot contract cannot be
     proven.
5. **LLVM and executable inspection.** Extend `lir::Vtable` with the drop
   thunk function index and the layout metadata needed for the prefix words
   (size, alignment, marker bitmap, method slot count, ancestor count).
   `llvm-translator.cc` emits each vtable as a target-layout struct or byte
   array containing the three prefix words followed by exactly `M + A + 1`
   pointers; opaque incomplete tables emit null method placeholders in the
   `0..M-1` range, real ancestor pointers in the `M..M+A-1` range, and the
   drop pointer at `M+A`. `VtableAddr` yields the address of slot zero after
   the prefix; `VtableSlotLoad` remains a constant-index pointer load and must
   be verified against the total slot count. Drop thunks are emitted as
   internal-linkage LLVM functions and validated to have the `void(ptr)`
   signature. Because vtables and thunks are module-local, no new runtime
   symbol and no inspector hardcoding is introduced:
   `makeHostedExecutableLinkRequest` still projects only LLVM reported runtime
   symbols plus `__zom_runtime_exit`, and `ExecutableImageInspector` still
   requires executable, file-backed definitions of exactly those symbols and
   rejects unresolved runtime references.

**Payload storage safety invariant.** A shared module-owned constant used for
escaping concrete erasure is not owned by each `dyn` value. An owned `dyn`
value whose concrete type has a non-trivial drop action must point at
per-value owned payload storage for the duration of its obligation. Erasure of
a non-trivial concrete value into a shared constant must fail closed.
`ModuleLowerer::allowsConstantData` currently iterates only
`vtable.functionIndices()` and checks each callable body's first local is a
`Parameter` whose type is a `ReferenceTypeData` with `Mutability::Const`; it
returns vacuously true when `functionIndices` is empty. G4.2 must additionally
require the concrete type's drop glue to be trivial (recursively no declared
`deinit` and no field or alternative with a non-trivial drop action) before
`lir-fat-pointers.cc::eraseConcrete` may place an escaping erased payload in
module constant data; a table with null opaque placeholders must not bypass
that check. Erasure into a function-local temporary slot is admitted only
when the value does not escape that slot's lifetime; an escaping owned `dyn`
value requires per-value storage before G4.2 can admit it. This invariant
prevents a drop thunk from mutating or double-dropping shared constant data.
The storage strategy for escaping owned `dyn` values is listed under Open
Questions.

### Runtime Drop ABI And `__zom_drop` Disposition

The source facts at the RFC baseline are:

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
check in `lir-verifier.cc`, update `lir-verifier-test` to reject declarations
and module definitions of it as outside the reserved runtime domain, remove
`runtime/drop.c` from `scripts/check-coverage-lcov.py`, and update the three
design notes plus the RFC 0068 runtime-symbol list at the next RFC 0068
reconciliation. Keep `runtime/alloc.{h,c}` and its four `__zom_heap_*` entries
unchanged. Keep `ExecutableImageInspector` free of any drop symbol name:
normal-path cleanup is static module-local glue or a module-local vtable
thunk, and no generated module references a runtime drop entry. No
replacement `__zom_*` symbol is added.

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
| G4.0 | This RFC draft | Normal-path contract, shape table, vtable/thunk layout, dynamic action chain, `__zom_drop` disposition, and verification plan are frozen in a DRAFT RFC. |
| G4.1 | Object and union/error-union closure | Marker proof, `hasDropComponent`, `scopedDropTypes`, drop-plan positional projection, overlay and built-MIR validation, optional-object HIR rejection, and tag-guarded LIR expansion agree for `ObjectTypeData` and uniquely-roled tagged `UnionTypeData`; untagged, missing-role, or multi-role unions fail closed; regression tests cover reverse order, maximal `deinit`, inactive payloads, and missing tagged layout. |
| G4.2 | Dynamic dispatch | `LogicalDropDynamicAction` is produced and verified through MIR/native adapter/LIR/LLVM; vtable prefix and drop slot layout and thunks are emitted; `&dyn` non-owning behavior is pinned; escaping owned `dyn` non-trivial erasure fails closed. |
| G4.3 | Runtime drop ABI closure | `__zom_drop` is removed from the archive, LIR closed set, tests, coverage requirements, and docs; structured glue and vtable thunks are the sole normal-path mechanism. |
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
  logical drop actions: declared `deinit` as the maximal action, structured
  builtin descent, and vtable `drop_in_place` thunks for owned existentials.
  G3 must not define a second cleanup semantics. G4's verifiers keep unwind
  edges out of the admitted flow subset until G3 extends them.

## Repository Impact

| Area | Paths | Owner |
|---|---|---|
| Marker proof, drop-component discovery, structural container facts, union marker subject and step, semantic type carriers | `compiler/checker/body/marker-proof.{h,cc}`, `compiler/checker/facts/signature-facts.{h,cc}`, `compiler/checker/facts/signature-fact-records.cc`, `compiler/checker/facts/signature-impl-source.cc`, `compiler/checker/inference/checked-facts-codec.cc`, `compiler/checker/core/marker-authority.{h,cc}`, `compiler/type/core-distribution.{h,cc}`, `compiler/type/semantic-type-data.h`, `docs/spec/chapters/03-types.md` | `binder-checker` |
| Drop plan, overlay projection validation, executable MIR discharges, dynamic action, runtime archive | `compiler/ownership/overlay/overlay-drop-plan.cc`, `compiler/ownership/overlay/overlay-project.cc`, `compiler/ownership/overlay/ownership-event-overlay.{h,cc}`, `compiler/ownership/overlay/drop-elaborated-mir.{h,cc}`, `compiler/ownership/facts/init.cc`, `compiler/ownership/facts/resources.{h,cc}`, `runtime/drop.{h,c}`, `runtime/CMakeLists.txt`, `docs/spec/chapters/14-memory-management.md` | `runtime-memory` |
| Error-union tagged payload semantics and panic/abort boundary documentation | `docs/spec/chapters/11-error-handling.md`, `compiler/diagnostics/**` | `error-system` |
| HIR destructor-scope discovery, optional-object HIR rejection, built-MIR projection validation, native action adapter, LIR drop lowering, error-union role lowering and extraction, vtable layout, constant erasure, LLVM emission, runtime symbol verification | `compiler/hir/hir-internal.{h,cc}`, `compiler/hir/build/collect-callable-header.cc`, `compiler/hir/build/recursive-hir-builder.cc`, `compiler/hir/build/recursive-hir-destructors.cc`, `compiler/hir/build/hir-builder.cc`, `compiler/mir/built-mir.cc`, `compiler/mir/build/recursive-mir-places.cc`, `tools/zomc/zomc-native.cc`, `compiler/lir/lir-drop-lowerer.cc`, `compiler/lir/lir-module-lowerer.cc`, `compiler/lir/lir-module.h`, `compiler/lir/lir-error-lowering.cc`, `compiler/lir/lir-legalization.cc`, `compiler/lir/lir-function-lowerer.cc`, `compiler/lir/lir-function-lowerer-internal.h`, `compiler/lir/lir-fat-pointers.cc`, `compiler/lir/mir-to-lir.h`, `compiler/lir/mir-to-lir-internal.h`, `compiler/lir/verify/lir-verifier.cc`, `compiler/backend/llvm/llvm-translator.cc` | `ir-backend` |
| G2 Linear guard and async frame drop interface contracts | `runtime/task/**`, `docs/spec/chapters/15-concurrency.md` | `concurrency` |
| Design notes and task-list alignment | `docs/design/ir/runtime-allocator-abi.md`, `docs/design/ir/lir.md`, `docs/design/ir/task-runtime-abi.md`, `docs/design/remaining-work-task-list.md` | `spec-audit` |
| Unit tests, LLVM tests, runtime C ABI test, coverage gates, CI workflow | `tests/unittests/compiler/checker/body/marker-proof-test.cc`, `tests/unittests/compiler/checker/facts/signature-facts-test.cc`, `tests/unittests/compiler/checker/facts/signature-facts-codec-test.cc`, `tests/unittests/compiler/checker/inference/checked-facts-test.cc`, `tests/unittests/compiler/type/core-distribution-test.cc`, `tests/unittests/compiler/mir/built-mir-test.cc`, `tests/unittests/compiler/ownership/overlay/ownership-event-overlay-test.cc`, `tests/unittests/compiler/ownership/overlay/ownership-drop-elaboration-test.cc`, `tests/unittests/compiler/ownership/facts/ownership-capture-test.cc`, `tests/unittests/compiler/ownership/facts/ownership-linear-source-test.cc`, `tests/unittests/compiler/lir/mir-to-lir-test.cc`, `tests/unittests/compiler/lir/lir-module-test.cc`, `tests/unittests/compiler/lir/lir-fat-pointers-test.cc`, `tests/unittests/compiler/lir/lir-verifier-test.cc`, `tests/unittests/compiler/backend/llvm-translation-test.cc`, `tests/unittests/runtime/drop-test.cc`, `tests/unittests/runtime/runtime-c-abi.c`, `tests/unittests/runtime/CMakeLists.txt`, `scripts/check-coverage-lcov.py`, `scripts/check-ownership-coverage.py`, `.github/workflows/CI.yml` | `verification` |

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
  rejected in HIR (`containsOptionalObjectSemanticType` and
  `supportsValueType`) with ZOM4099 and fail closed in discovery, projection
  validation, and expansion.
- Owned `dyn` values require per-value storage before a non-trivial drop
  thunk may run. Shared constant erasure is rejected for a concrete type
  with a non-trivial drop action, and `allowsConstantData` must combine its
  const-receiver method check with that recursive drop-triviality check,
  preventing a thunk from mutating or double-dropping shared read-only data.
- The vtable prefix words and drop slot are bounded and verified: every
  emitted table has canonical `M + A + 1` pointer slots after the prefix,
  method and ancestor slot indices stay within `M + A`, the drop slot is
  exactly `M + A`, opaque incomplete tables keep null method placeholders
  without shortening the slot array, ancestor slots are initialized from the
  closed hierarchy, the thunk is an internal function with the exact
  `void(ptr)` signature, and super-vtable ordinals cannot be self-referential
  or out of range. `VtableSlotLoad` indices are checked against the total
  slot count.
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
  array to a prefixed structure with a drop slot. Existing tests that inspect
  method indices or upcast slots remain valid for method/ancestor indices, but
  vtable initialization and inspection tests need updates for the prefix and
  final slot.
- Realizing the vtable drop slot requires emitting drop thunks and ensuring
  every concrete erasure provides per-value storage for owned non-trivial
  values. Escaping owned `dyn` erasure may be deferred or fail closed until a
  storage strategy lands, which reduces initial G4.2 coverage but preserves
  safety.
- Removing `__zom_drop` is a runtime archive/API removal. It is safe because
  no production compiler path calls it and the symbol is a no-op, but runtime
  C tests and coverage requirements must be updated in the same change.
- Drop plans and LIR lowering become larger for unions and dynamic dispatch.
  Deterministic ordering and verifier cross-checks limit blast radius; each
  phase has its own regression suite and can be reverted independently.
- A union value type carrying multiple `(valueType, successType)` error-union
  roles in one module fails closed at G4.1 because `unionAlternativeTag`
  requires a module-unique recorded role. Per-local disambiguation through
  `FunctionLowerer::localSuccesses` is tracked as a non-blocking follow-up.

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
   and union positional projections validated by `verifyMirStructure`,
   `MirRvalueKind::ErrorUnion` initialization plans, optional-object HIR
   rejection with ZOM4099, tag-guarded union LIR lowering that requires a
   module-unique recorded error-union role, object LIR expansion, and
   preservation of the existing fail-closed `expandBuiltin` root/non-leaf
   guard.
2. Land G4.2 with the dynamic action chain, vtable prefix/drop-slot layout,
   drop thunk emission, LLVM updates, and payload storage fail-closed guards.
3. Land G4.3 removing `__zom_drop` after no production or test path needs it,
   updating the runtime archive, runtime tests, LIR verifier, coverage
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
tagged payload cleanup and fail-closed untagged unions. Update
`docs/spec/chapters/14-memory-management.md` with the all-shape cleanup table
and non-owning slice/reference rules. Update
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
module-local functions and need no link or inspection profile changes beyond
the existing runtime symbol rules. Coverage and CI gates must be updated in
the same commits as code changes: remove `runtime/drop.c` from the coverage
validator requirement when the file is deleted, and keep canonical oracles
fresh for the marker schema change.

## Acceptance Criteria

- The RFC is indexed in `docs/rfc/README.md` as `DRAFT` with empty `approvers`,
  and this file passes `scripts/check-rfc.py`.
- The fourteen-shape table and all boundary rows (slice, dynamic array, generic
  instantiation, unwind, source `new`/`delete`) are documented with explicit
  fail-closed rules.
- G4.1 proves object fields are discovered through `hasDropComponent` and
  `scopedDropTypes`, projected and validated through `storedFieldProjections`,
  `validDropField`, and `verifyMirStructure` without changing the
  nominal-only `ownedStructure`, and dropped in reverse declaration order
  across marker proof, drop plan, MIR verification, and LIR expansion, while
  preserving the existing fail-closed `expandBuiltin` root/non-leaf guard;
  optional object fields are rejected recursively in HIR with ZOM4099
  (`containsOptionalObjectSemanticType`, `collectCallableHeader`, and
  `supportsValueType`) and fail closed in drop discovery, projection
  validation, and expansion.
- G4.1 proves error-union tagged payload cleanup projects alternatives in
  canonical order as variantless positional fields, resolves each alternative
  tag through `ModuleLowerer::unionAlternativeTag` requiring a unique
  recorded error-union success role (tag zero for success and `1..n` for
  residuals), emits an i32 tag `SwitchInt` guard for every active alternative
  step in `FunctionLowerer::guardVariants`/`lowerDrop`, maps payload offsets
  through `ModuleLowerer::extractionIndex` to `record.payloadFields[tag]`,
  drops only the active tag, covers zero-sized payloads, and rejects bare,
  missing-role, or multi-role tagged layouts fail-closed; per-local multi-role
  disambiguation through `FunctionLowerer::localSuccesses` is tracked as a
  non-blocking follow-up.
- G4.2 proves owned `dyn` values carry the two-word carrier, invoke the final
  vtable drop slot at canonical index `M + A` with a verified `void(ptr)`
  internal thunk, keep canonical slots across opaque `!complete` tables,
  preserve the drop action through cast routes, never drop through `&dyn`,
  `&mut dyn`, or raw pointers, and reject shared-constant erasure of a
  concrete type with non-trivial drop glue. Untagged or unsupported
  existential layouts fail closed.
- G4.3 proves `__zom_drop` is removed from `runtime/CMakeLists.txt`, the
  archive, the closed LIR runtime symbol set, runtime tests, and coverage
  requirements, while `runtime/alloc.{h,c}` and executable inspection remain
  clean and no new runtime drop symbol is added.
- G2 and G3 interface contracts are recorded and G3 landing pads are explicitly
  out of G4 scope.
- Required verification gates on the frozen implementation commits pass:
  debug unit matrix on Linux and macOS, the Linux LLVM backend job, direct
  runtime C ABI test, changed non-LLVM incremental line coverage of at least
  75 percent, and the repository gates listed in the Test Plan.

## Implementation Plan

1. Extend the marker system with the Union structural subject and alternative
   step (`0x06` and `0x07`), update the Copy/Send core marker policy and
   canonical codecs (`signature-facts`, `signature-fact-records`,
   `signature-impl-source`, `checked-facts-codec`), add object/union branches
   to `hasDropComponent`, add object/union traversal to
   `HirBuildContext::scopedDropTypes`, and add optional-object HIR rejection
   through `containsOptionalObjectSemanticType`, `collectCallableHeader`, and
   `supportsValueType`; keep `ownedStructure` nominal-only.
2. Add object and union positional projection to `storedFieldProjections`
   and validation to `validDropField` and `verifyMirStructure`, reuse the
   existing four-branch `foldProjectionTree` without a union bypass, admit
   `MirRvalueKind::ErrorUnion` initialization plans in `overlay-project.cc`
   and `facts/init.cc`, and add object and union LIR expansion while
   preserving the existing fail-closed `expandBuiltin` final check.
3. Implement tag-guarded union/error-union tagged payload drop:
   `ModuleLowerer::unionAlternativeTag` requires a unique recorded role in
   `errorUnionSuccesses` and returns `zc::none` for missing or multi-role
   layouts; `expandBuiltin` validates `carrier(id)` and
   `unionAlternativeTag` before pushing canonical alternative positional
   projections; `FunctionLowerer::guardVariants` and `lowerDrop` emit
   per-alternative i32 tag `SwitchInt` guards through
   `isUnionAlternativeStep`; `ModuleLowerer::extractionIndex` maps positional
   indices to `record.payloadFields[tag]`, with failures returning
   `InvalidMir`/`UnsupportedFeature`. Per-local multi-role disambiguation is a
   non-blocking follow-up.
4. Produce `LogicalDropDynamicAction` from the ownership overlay with verified
   dispatch evidence, carry it through executable MIR, map it in
   `zomc-native.cc`, and add LIR `NativeDynamicDrop` resolution and lowering.
5. Extend LIR vtable metadata with canonical method/ancestor counts, emit
   prefix words and the final drop slot while keeping opaque `!complete`
   tables at canonical length with initialized ancestor slots, synthesize
   internal drop thunks with the `void(ptr)` contract, and update LLVM
   translation and LIR verification.
6. Enforce the owned `dyn` payload storage safety invariant by extending
   `allowsConstantData` with a recursive drop-triviality check and failing
   closed for non-trivial concrete values erased into shared constants, and
   record the storage strategy for escaping values as an open question.
7. Remove `__zom_drop` from the runtime archive, LIR runtime domain, runtime
   tests, coverage requirement list, and design documentation in the G4.3
   closure change after G4.1 and G4.2 are green.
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
    reverse declaration cleanup, nested postorder cleanup, partial
    initialization, nested declared `deinit`, overwrite move-flag guards,
    fail-closed optional object fields, and recursive HIR rejection
    (`FunctionBodySemanticsUnavailable` / ZOM4099) for optional objects in
    parameters, returns, and tuple-nested containers, while asserting that
    `ownedStructure` remains nominal-only.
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
    verification, `NativeDynamicDrop` through `nativeDropActions`, LIR
    vtable/drop-slot verification, canonical `M + A + 1` sizing for complete
    and opaque `!complete` tables, drop thunk signature/body checks, the
    `allowsConstantData` const-receiver plus drop-triviality gate, and
    non-owning `&dyn`/`&mut dyn`/raw-pointer behavior.
  - Add LLVM translation tests for vtable prefix words, method/ancestor/drop
    slot layout including opaque placeholders, internal drop thunks, and
    indirect drop slot loads.
  - Update `tests/unittests/runtime/drop-test.cc` removal and
    `tests/unittests/runtime/runtime-c-abi.c` in G4.3; the runtime C ABI
    test (`runtime-c-abi-test`, ctest `runtime-c-abi`) links the delivered
    archive and entry object directly and must continue to pass on Linux and
    macOS without `__zom_drop`.
  - Add negative checks that `lir-verifier-test` rejects `__zom_drop`
    declarations and definition-domain misuse after G4.3, and that
    `runtime/drop.c` is absent from coverage required sources.
- Lit tests and conformance:
  - Add source-level lit cases for object/union/dyn cleanup where the
    frontend admits them, and negative cases for untagged unions and optional
    object fields (ZOM4099), unsupported multi-behavior or open generic `dyn`,
    and non-trivial shared-constant erasure.
  - No parser grammar or AST change is introduced, so the five-way spec
    alignment suite must remain green with the updated type chapter text.
- Coverage:
  - Changed non-LLVM compiler and runtime implementation files in this RFC
    must reach at least 75 percent incremental line coverage in the ownership
    coverage report (`build-coverage/coverage/ownership/report.json`), in
    addition to the existing repository floor and baseline checks in
    `scripts/check-ownership-coverage.py`. Files compiled only with the LLVM
    backend remain covered in the Linux LLVM job and listed in
    `tests/coverage/ownership-exemptions.json`.
- Generated files and format:
  - Regenerate any canonical signature-facts oracles affected by the new
    marker subject and step tags; run `python3 scripts/check-rfc.py`,
    `python3 scripts/check-english-only.py --check`,
    `python3 scripts/check-diff-hygiene.py --check`,
    `python3 scripts/check-no-internal-versioning.py --check`,
    `scripts/run-repo-lint.sh`, and `python3 scripts/check-format.py` on the
    frozen commits.

## Open Questions

- Per-local disambiguation of a union value type that carries multiple
  `(valueType, successType)` error-union roles in one module. G4.1 resolves
  union alternative tags only through the module-unique
  `errorUnionSuccesses` role and fails closed (`zc::none`) when the role is
  missing or more than one role is recorded. Using
  `FunctionLowerer::resolveLocalCarriers`/`localSuccesses` to disambiguate the
  dropped local is a non-blocking follow-up enhancement.
- The target layout for 32-bit pointers and alignment of the u64 marker bitmap
  has not been specified for a 32-bit target. G4 initially admits the existing
  64-bit Linux and macOS targets; a 32-bit layout contract must be frozen
  before enabling such a target.
- Escaping owned `dyn` values with non-trivial drop glue need per-value owned
  payload storage. Whether that storage is a heap allocation through the G1
  allocator, an inline carrier extension, or another target representation is
  unresolved; until it is decided, non-trivial erasure into shared constants
  fails closed.
- Zero-sized fields with declared `deinit` side effects currently have no
  physical storage; the lowering address for such a side-effect call must be
  defined or the shape explicitly rejected before it is admitted.
- If cross-module or FFI `dyn` values later require shared vtable or thunk
  visibility, the module-local internal-linkage thunk contract must be
  revisited with a separate ABI decision.
- Formal review must assign discussion, decision, and implementation tracking
  links before this RFC can move from `DRAFT` to `REVIEW`.

## Status History

| Date | Status | Notes |
|---|---|---|
| 2026-12-23 | DRAFT | Initial formal RFC draft for all-shape non-unwind drop glue and runtime drop ABI; approvers intentionally empty. |
