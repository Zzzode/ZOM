# RFC 0066 step-6 decision: task `join` return type in the i64-only slice

Status: decided 2026-11-21, recorded as a deviation from the literal RFC 0066
spelling pending Tech Lead review. Branch `rfc0060-task-runtime`, local
commits only.

## Context

RFC 0066 (sections 177-203) specifies the core task module as

```zom
class Task<T> {
  private handle: i64,
  public fn join(#[zom::param::move] this) -> T {
    return __zom_task_join(this.handle);
  }
}
#[zom::intrinsic(role = task_join)]
fn __zom_task_join(handle: i64) -> i64;
```

The body checker validates each method body exactly once against the
**open** parametric self; there is no per-instantiation body binding
(method bodies are not re-checked after monomorphization). In that open
body `this.handle` has type `i64` (the declared field width), so
`__zom_task_join(this.handle)` has type `i64`, but the method declares
`-> T` where `T` is an open type parameter. `i64` does not unify with
`T`, so the body is rejected with a genuine `ZOM4009` type mismatch.

This was confirmed empirically with a `MirPipelineProbe` matching the
RFC shape (a free function standing in for the core-private intrinsic):
one `ZOM4009`, zero internal incidents, no HIR/MIR published. The C1+C2
keystone (commit b5ca4609) opens the receiver-field call-argument
lowering but cannot change this open-body type rule.

The G1/G2 work in RFC 0066 R6 covers the method *signature* and the
*call-site* monomorphization (`Task<i64>::join` rewrites parametric
types with ground arguments at the call). It does not add per-instance
checking of the method *body*, which is what reconciling an `i64` return
expression with an open `-> T` result would require.

## Options

### Option A (chosen): declare `join -> i64` for the i64-only slice

```zom
public fn join(#[zom::param::move] this) -> i64 {
  return __zom_task_join(this.handle);
}
```

The open body now returns `i64` into an `i64` result and compiles end to
end (verified: zero diagnostics, zero incidents, one HIR and one MIR
module). `Task<T>` stays generic because `__zom_task_spawn` returns
`Task<i64>` and the negative impl is over `Task<i64>`.

- Cost: deviates from the RFC's literal `-> T` spelling. At the only
  admitted instantiation `Task<i64>`, `T = i64`, so the observed caller
  type is identical; the consumer fixture (`let answer = task.join();`
  with `entry() -> i64`) is unchanged. A future non-i64 handle width
  would need the method generalized, but no other width is admitted in
  this slice and the runtime ABI is hardwired to i64.
- Benefit: one-word change, no type-system architecture work, keeps the
  fail-closed guarantees and the entire C1+C2 keystone.

### Option B: implement per-instantiation generic method body checking

Validate the body against ground `T = i64` during monomorphization
instead of once against open `T`, generalizing `validateInstanceBody`
and the body checker's single-pass model.

- Cost: a large, cross-cutting change to the checker architecture
  (per-instance body bindings, re-running the fact pipeline for each
  ground instantiation, reconciling open and ground facts). It is the
  generally correct mechanism but is well beyond the step-6 milestone and
  risks the established open-body rails.
- Benefit: the RFC's exact `-> T` spelling compiles and any future handle
  width generalizes without touching core.

## Decision

Adopt Option A for this slice and record the deviation. The first task
runtime is i64-only by construction (the intrinsic signatures and the
freestanding ABI are i64), so `join -> i64` is honest about the admitted
width and observationally identical to `-> T` at `Task<i64>`. Option B is
the right home for a truly generic `join` when a second handle width is
introduced; it should be its own RFC-sized effort, not folded into the
step-6 distribution work.

The `class Task<T>` declaration, the `Move` receiver, the
`impl !Copy for Task<i64>;` negative impl, and the two body-less
intrinsic declarations are unchanged from RFC 0066; only the method
result type differs.
