# Chapter 22 — Orphan Rule and Coherence

> **Normative**
>
> This chapter defines the impl-locality and overlap checks implemented for one
> checked source compilation. Cross-module and cross-package coherence is not a
> language guarantee until RFC 0008 and RFC 0012 are implemented.

## 22.1 Impl Heads

An ordinary impl publishes one impl head consisting of one interface
instantiation and one self-type pattern. A bodyless marker declaration
publishes one concrete marker fact keyed by marker identity and closed target
type. Transparent aliases do not create a new nominal declaration for the
orphan rule.

An ordinary impl with a bare generic self type is a blanket impl. Marker facts
are concrete and cannot contain impl-owned or unresolved type parameters.
Other compound generic overlap and constraint satisfiability are outside the
implemented coherence surface.

## 22.2 Locality

An impl is local when at least one of these declarations occurs in the module
containing the impl:

1. the implemented interface or marker; or
2. the named self type.

If neither declaration is local, the impl is rejected with registered
`ZOM4054 OrphanImpl`.

Locality is module-scoped, not compilation-scoped. Declaring an interface in a
sibling module of the same package does not make `impl ThatInterface for
ForeignType` local to the module that writes it; the interface must be declared
in that module. This is the narrower of the two readings an implementer might
expect, and it is what the checker enforces.

Imports and aliases do not turn a declaration into a local declaration. A
tuple, function, union, reference, pointer, array, or generic parameter does not
acquire locality merely because a nested type is local.

A primitive type is not declared in any module, so an impl whose self type is
primitive is local only through clause 1: the interface must be declared in the
module containing the impl. `core` relies on this: each primitive method
interface is declared in the same module that implements it for the primitive.

There is no inherent-impl form for primitives. Methods that extend a primitive
are always interface methods, so the locality rule above is the only route by
which a primitive acquires one.

## 22.3 Conflicting Impls

Two ordinary impls conflict when they name the same interface and either:

- their self-type names are equal; or
- either impl is a blanket impl.

Two explicit marker facts conflict when they have the same marker identity and
the same closed target type. Positive and negative facts for the same key also
conflict.

The later source declaration is rejected with registered `ZOM4017
ConflictingImpl`, and the earlier declaration is attached as a `ZOM4071
PreviousImplHere` note. The compiler does not select one impl by relative
specificity or silently replace an earlier impl.

```mermaid
flowchart TD
    I[Ordinary impl or marker fact] --> L{Interface, marker, or self type local?}
    L -->|no| O[ZOM4054 OrphanImpl]
    L -->|yes| H[Compare canonical impl heads or marker keys]
    H -->|exact or blanket overlap| C[ZOM4017 ConflictingImpl]
    H -->|disjoint| A[Accept impl]
```

## 22.4 Diagnostic Ownership

The authoritative checker registry defines:

| Code | Name | Meaning |
|---|---|---|
| `ZOM4017` | `ConflictingImpl` | Two implemented coherence heads overlap |
| `ZOM4054` | `OrphanImpl` | Neither the interface nor the named self type is local |
| `ZOM4071` | `PreviousImplHere` | Related note naming the earlier conflicting declaration |

Additional locality, polarity, constraint-overlap, or cross-module diagnostics
must be registered with typed emission and conformance tests before this
chapter cites them.

## 22.5 Required Evidence

The implemented surface requires tests for:

- a local interface with a non-local self type;
- a non-local interface with a local named self type;
- a non-local interface with a non-local self type;
- duplicate impl heads;
- a blanket impl followed by a concrete impl; and
- a concrete impl followed by a blanket impl;
- duplicate marker facts; and
- conflicting positive and negative marker facts for one key.

RFC 0008 owns the future global coherence index. Its cross-module rules remain
proposal-only until corresponding multi-source implementation and conformance
tests land.
