---
rfc: 57
title: Closure Representation and Non-Capturing Closures
type: compiler
status: ACCEPTED
author: ZOM Compiler Team
review-manager: rfc
required-owners: [binder-checker, ir-backend, runtime-memory, spec-audit, verification]
approvers: [binder-checker, ir-backend, runtime-memory, spec-audit, verification]
created: 2026-11-03
updated: 2026-11-03
area: compiler
requires: [10, 21, 53, 56]
supersedes: []
superseded-by: []
discussion: docs/rfc/tracking/0057-closure-representation-review.md
decision: docs/rfc/tracking/0057-closure-representation-review.md#decision-record
implementation: docs/rfc/tracking/0057-closure-representation-review.md#implementation-tracker
tracking-issue: docs/rfc/tracking/0057-closure-representation-review.md#implementation-tracker
---

# RFC 0057: Closure Representation and Non-Capturing Closures

## Summary

This RFC defines the first executable closure slice. A non-capturing
closure assigned to a local and called directly in the same body lowers to
the closure's anonymous function with zero allocations. The local binding
names that function at the call site. A subsequent slice adds function
addresses for closures used as values.

The non-normative decision input is
[`docs/design/language/closure-representation-decision-points.md`](../design/language/closure-representation-decision-points.md).

## Motivation

A non-capturing lambda is semantically an anonymous function and, when called
directly, has the same calling semantics as a named function. Closure
expressions already supply binding and capture facts. The first executable
slice needs callable signature publication, executable body ownership, and
call resolution for the closure's local binding.

## Goals

- Execute an annotated, non-capturing closure called through its local binding.
- Resolve the direct call to the anonymous closure definition and reuse scalar
  calls and their existing carriers.
- Preserve allocation-free execution for this admitted closure shape.

## Non-Goals

- Capturing, escaping, generic, or raising closures.
- Calling through function-typed parameters or dispatching through callable traits.
- Extending the indirect call carrier in the direct-call slice.

## Prior Art

- **Surveyed industry winners.** Rust closures (`Fn`/`FnMut`/`FnOnce` with an
  unboxed code/environment pair and monomorphized direct calls), C++ stateless
  lambdas (a value that converts to a bare function pointer), Go escaping
  closures (a heap-allocated environment record), and Swift context
  pointers. The staged plan copies Rust's representation for eventual
  capturing closures and C++'s zero-cost stateless form for slice 1.
- **Checklist per language feature.**
  - *Problem solved*: callable values in the language cannot be built or
    invoked; both drain.
  - *Pitfalls*:
    1. Forcing an allocation for a non-escaping closure. Avoided: slice 1
       carries no environment at all; later slices keep the unboxed pair and
       allocate only on escape.
    2. Coupling callable types to a trait hierarchy before dispatch needs it.
       Avoided: slice 1 uses the existing structural `FunctionTypeData`.
    3. Inventing a second specialization path for generic closures. Avoided:
       later generic closures reuse the RFC 0056 instance pipeline.
  - *Bugs and risks*: function-pointer type identity across modules (a code
    pointer is a concrete `fn(...)` type, not an existential); call argument
    ABI mismatch between direct and indirect call lowering; capture soundness
    is explicitly out of scope and remains blocked at HIR.

## Guide-Level Explanation

```zom
fn entry() -> i32 {
    let f = fn(n: i32) -> i32 {
        return n;
    };
    return f(42);
}
```

The closure declares its parameter and result types. The call uses its local
binding in the same function and returns 42.

## Reference-Level Design

### Compositional native consumption

MIR retains closure addresses as function-address rvalues and invocation
as code-pointer terminators. Module lowering resolves the address through
its callable table and lowers every typed argument and the normal
continuation through the general call path. The closure admission rules
bound the source forms. The LIR verifier checks the emitted symbol and
carrier references.

### Representation Decision

1. **Slice 1: direct call.** The closure has the structural function type
   `FunctionTypeData { parameters, success, raises }`. Its local binding names
   the anonymous function and the call carries that definition identity.
2. **Slice 1.5: function address.** A closure used as a value has a bare
   code pointer. The value carries no environment.
3. **Later: unboxed pair.** Capturing closures become a concrete two-slot
   value `{ code pointer, environment pointer }`, with the capture mode
   determining borrow requirements. This RFC reserves that direction but
   changes no carrier for it.
4. **Later: boxed escape.** A closure that outlives its defining frame is
   promoted to a heap environment only when escape is proven. This requires
   the allocator ABI from the backend work and is not scheduled here.

Call-site-local non-escaping closures will never allocate.

### Checker

- A `LambdaExpression` with a declared (non-inferred) parameter and return
  type and a zero-capture body produces a value node typed with
  `FunctionTypeData` over its declared signature. The existing
  `DefinitionKind::Closure` requirement and the (empty) capture facts cover
  the body; the new gate admits the literal only when the inferred and
  explicit capture sets are both empty.
- A call whose callee resolves to an owner-local of structural function type
  produces a new callable-value call shape: argument count and per-argument
  types match the function type, the success type is the local's function
  type success, and the call is in the admitted positions (direct return or
  single-local initializer). Calls through function-typed *parameters* stay
  rejected in slice 1: they are escaping values and need the indirect-call
  ABI arguments below without an in-module callee to verify against.
- Capturing lambdas, generic lambdas, `raises` lambdas, and inference of an
  unannotated return type keep draining with the existing ZOM4099 behavior.

### HIR

- A closure value node references the anonymous closure owner and carries no
  captured slots. The HIR structural verifier gains the closure value shape
  (owner must be a `DefinitionKind::Closure` with zero captures) and the
  callable-value call shape (callee is an in-body owner local of function
  type whose owning closure is non-capturing).

### MIR

- For slice 1 no new rvalue or terminator is required: the admitted call site
  resolves its local binding to the anonymous closure `DefId` and emits a
  normal `MirCallableIdentity::Source` call edge, exactly as a named-function
  call does. The closure is an ordinary post-elaboration `MirFunction` keyed by
  its anonymous owner local key.
- Slice 1.5 (closure used as a value but still non-escaping, or passed
  locally) introduces a new rvalue kind `FunctionAddress`: one `ir::DefId`
  materializing a code address, with a new canonical codec tag, independent
  re-decode verifier slot, and revision fold. It pairs with a plain
  code-pointer indirect call: either a minimal form of
  `MirIndirectCallTerminator` carrying `{ pointer, arguments, destination,
  normalTarget }` or a parallel terminator chosen to leave the dyn-dispatch
  validator surface untouched.
- The closure-local assignment stores the function address only at slice 1.5;
  at slice 1 the binding exists for name resolution but carries no value slot
  in the caller.

### LIR and LLVM

- Slice 1 needs neither: the direct `Source` call edge lowers through the
  existing named-function call path, with the closure function symbol
  replacing a named callee symbol in the same positional two-function (or
  joined) module layout.
- Slice 1.5 adds a statement materializing a function symbol into an
  integer-pointer slot (an internal function pointer constant using the
  existing pointer carrier) and a plain indirect call over that slot without
  the dyn receiver/vtable prefix. Module lowering resolves the closure owner in the callable table.
  The structural verifier checks the function-symbol reference and indirect
  call carriers.

### Scope Boundaries

Admitted end to end in slice 1:

- non-capturing lambda, fully annotated signature, no `raises`;
- assigned to exactly one owner local in the defining body;
- called directly from that body in the direct-return or
  returned-local-initializer position;
- scalar carriers admitted by the closure source contract.

Rejected (unchanged user-facing behavior, ZOM4099):

- any capture (explicit or inferred), generic closures, `raises`;
- storing the closure in a struct/array/field, returning it, or passing it as
  an argument (escaping values);
- calling through a function-typed parameter;
- inferred unannotated closure return type.

## Repository Impact

| Area | Paths | Owner |
|---|---|---|
| Closure identity, signature, and call facts | `compiler/identity/**`, `compiler/binder/**`, `compiler/checker/**`, `compiler/driver/**` | `binder-checker` |
| Closure bodies and scalar call lowering | `compiler/hir/**`, `compiler/mir/**`, `compiler/lir/**`, `compiler/backend/llvm/**` | `ir-backend` |
| Capture and allocation boundary review | `compiler/ownership/**`, `runtime/**` | `runtime-memory` |
| Closure admission and contributor documentation | `docs/spec/chapters/04-expressions.md`, `docs/design/language/**` | `spec-audit` |
| Unit, conformance, native execution, and parity evidence | `tests/**` | `verification` |

## Security And Safety Impact

Capture-free closures carry no captured storage. The checker and HIR verifier
enforce the empty capture set and the same-body call boundary. Reference and
move captures require the ownership evidence tracked in RFC 0007.

## Drawbacks And Risks

The first slice supports only the existing scalar carriers and call positions.
Closure identities, argument types, and return carriers must agree through
checking, lowering, and translation validation. The value-carrier slice adds
an indirect call boundary that needs independent ABI and ownership checks.

## Alternatives Considered

- **Boxed environment for every closure.** Uniform convention but mandates an
  allocator ABI that does not exist and silently heap-allocates
  call-site-local closures. Rejected for slice 1, revisited for escapes.
- **Desugar non-capturing direct calls to named functions at the checker.**
  Hides the value semantics the language needs next and leaves function
  pointers unrepresentable, so every later slice reopens this one. Rejected.
- **Adopt callable traits immediately.** Correct endpoint, but the mode
  distinctions only matter once captures exist; pulling trait dispatch into
  this slice couples two independent systems. Deferred.

## Compatibility And Rollout

The direct-call slice reuses the existing MIR and LIR call contracts. Its
conformance and native fixtures land with closure identity, signature, and
body lowering. The function-address rvalue lands with its codec, verifier,
and all consumers as part of the value-carrier slice.

## Documentation And Teaching Plan

Document the admitted closure behavior alongside existing closure syntax.
The guide example above exercises the direct-call slice. Record the
implementation evidence in the [review tracker](tracking/0057-closure-representation-review.md).

## Operational Readiness

The direct-call slice requires the existing LLVM object and native execution
tests. It introduces no runtime ABI or allocator requirement.

## Acceptance Criteria

- A same-body call resolves to the published closure definition, passes
  translation validation, and returns 42 in the native fixture.
- Invalid captures and unsupported call positions report ZOM4099 without a
  compiler incident.
- Sanitizer tests and both corpus parity channels pass.

## Implementation Plan

1. Publish identities and callable signatures for the admitted closures.
2. Check closure bodies and resolve calls on their local bindings.
3. Lower the closure body and call through the scalar direct-call paths.
4. Add the conformance, native execution, and parity evidence.

## Test Plan

- Build: `cmake --preset sanitizer` and `cmake --build --preset sanitizer`.
- Unit tests: checker admission, HIR closure and call nodes, and translation
  validation of closure ownership. Run `ctest --preset default --output-on-failure`.
- Conformance: closure fixtures with AST, grammar, and diagnostics expectations.
- Native: object emission and execution of the non-capturing closure fixture.
  Test function-address generation and indirect calls with the value-carrier slice.
- Parity: process and IR modes of `scripts/check-ir-parity.py`.

## Open Questions

None

## Status History

| Date | Status | Notes |
|---|---|---|
| 2026-11-03 | DRAFT | Initial proposal in `676e22c6`. |
| 2026-11-03 | REVIEW | Owner review recorded in the [review tracker](tracking/0057-closure-representation-review.md#owner-reviews). |
| 2026-11-03 | ACCEPTED | Five owner approvals and the decision recorded in `badf8ce4`. |
| 2026-11-03 | ACCEPTED | Direct-call scope clarified in `17050242`. |
