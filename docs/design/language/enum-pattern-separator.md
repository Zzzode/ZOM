# Enum Pattern Separator

How a pattern names an enum variant, and why that spelling matches the
construction form.

## Current Rule

A qualified enum pattern names the variant with `::`:

```zom
match (c) {
    when Color::Red => { return 1; }
    when Result::Ok(v) => { return v; }
}
```

The spelling is identical to the construction form, so one variant reads the
same way wherever it appears:

```zom
let c: Color = Color::Red;       // construction
match (c) { when Color::Red => { } }   // pattern
```

A qualified enum pattern written with `.` is rejected at parse time with
`ZOM2113`, which names the `::` form. The diagnostic is scoped to the two enum
pattern shapes: a path followed by a pattern argument list (`Type::Variant(x)`)
and a path that ends the pattern (`Type::Variant`). A record-variant pattern
keeps its own rule.

There is no second accepted spelling. Before this rule the parser accepted both
`Color.Red` and `Color::Red` as an enum pattern and silently matched the same
variant, so the same program had two spellings with one meaning.

The syntax accepts a path of any length, but the variant resolver names only
`Enum::Variant`. A longer path such as `Inner::Color::Red` is therefore legal
source the body slice cannot lower, and it is declined as a capability gap at
the match statement — `ZOM4099` in a free or trait function, `ZOM4125` inside
an inherent method — instead of reaching the checker's missing-fact invariant,
which would surface as an internal compiler error.

A two-segment path whose name does not resolve is a source error, not a
missing capability, so it is reported as one at the pattern that wrote it:

```zom
when Nope::Red => { }     // error: cannot find type `Nope` in this scope
when Color::Blue => { }   // error: No member named `Blue` exists in type conformance::Color
```

The qualifier resolves the way the resolver resolves every enum name — this
module's declarations first, then the published nominal signatures of imported
modules. When nothing in scope carries the name, the arm reports `ZOM4120`. When
the name resolves to an enum that declares no such variant, or to a struct or
class, the arm reports `ZOM4037` against that type.

A qualifier this slice cannot analyse is drained as a capability gap instead of
reported, because neither message would be true: a type alias, a type parameter,
an interface, and a name that two imported modules both publish. The slice does
not resolve any of them yet, and the fix a user would write — a qualified path
such as `core::ordering::Ordering::Less` — is itself drained.

## Why `::`

The language already gives `.` a specific meaning: projection out of a value or
a type. `order.id` projects a field; `Self.Output` projects an associated type.
An enum variant is not a projection, it is a member of a closed declaration
set, and `::` is the separator every other declaration reference uses: import
paths (`core::ordering::Ordering`), attribute paths (`zom::cfg`), marker paths,
and associated-type projections (`<T as Trait>::Assoc`). Naming a variant with
`::` keeps that one meaning intact.

### Prior art

Every mainstream language spells a variant the same way in patterns and in
expressions. The two families are:

| Family | Languages | Pattern | Construction |
|---|---|---|---|
| `::` | Rust, C++ (scoped enums) | `Color::Red` | `Color::Red` |
| `.` | Zig, Swift, Scala 3, Java, Kotlin, Haskell (qualified) | `Color.Red` | `Color.Red` |

ZOM follows the `::` family. The rule this replaced was a minority of one: it is
the only arrangement in which the same variant is spelled two ways depending on
the syntactic position, and it required learning a position-dependent rule that
carries no semantic information.

The migration cost if the choice proves wrong is a mechanical corpus respell.
The pre-change inventory was 24 tracked files and 60 occurrences, of which the
test corpus held 10 occurrences in 7 sources; the rest were integration
fixtures, three unit-test or benchmark sources, and documentation.

## Rejected Alternatives

- **Unify on `.` instead.** Rejected: it would require `.` to mean three things
  (member access, associated-type projection, variant reference) and would make
  `Color.Red` legal in value position, where it currently reports `ZOM3002`.
- **Accept both spellings.** Rejected: this was the state before the rule. Both
  parsed to the same node and matched the same variant, so neither spelling
  could be relied on and neither could be deprecated.

## Known Gaps

These are measured today and are not fixed by the separator rule.

1. **The qualified record-variant pattern has no separator rule.** A brace form
   with a type path (`Shape.Rect { w, h }`) parses with either separator and
   then drains as unsupported. RFC 0049 item 3 owns that construct; when it
   lands it must choose one separator, and `::` is the choice consistent with
   this note.
2. **A root-qualified pattern is unreachable.** `::Color::Red` does not parse,
   because pattern parsing requires an identifier as the first pattern token.
3. **The grammar oracle and the parser disagree on mixed separators.** The
   parsed path accepts `.` and `::` interchangeably, and the parser rejects any
   enum-shaped path that contains a `.` wherever it appears, so
   `Inner::Color.Red` reports `ZOM2113`. The ANTLR reject alternatives require
   the first separator to be `.`, so the oracle accepts that spelling. No corpus
   source uses a mixed path; pinning one would require the grammar to carry a
   lookahead predicate, which the grammar does not express today.

## Verification

- `tests/conformance/corpus/07-patterns/enum_pat_coloncol_pos_01.zom` accepts
  both a unit and a tuple variant written with `::`.
- `tests/conformance/corpus/07-patterns/enum_pat_period_reject_neg_01.zom`
  mixes an accepted `::` arm with two rejected `.` arms, one of them qualified
  to three segments, and pins the exact `ZOM2113` text for both. Because the
  two-segment text is identical before and after the corrected hint, the
  three-segment arm is what makes a regression in the hint building visible.
- `tests/conformance/corpus/07-patterns/enum_pat_overqualified_capability_neg_01.zom`
  pins the over-qualified path: the diagnostics expectation asserts `ZOM4099` at
  the match statement and `CHECK-NOT`s both an internal compiler error and an
  incident fingerprint.
- `tests/conformance/corpus/07-patterns/enum_pat_unknown_enum_neg_01.zom`,
  `enum_pat_unknown_variant_neg_01.zom`, and `enum_pat_struct_qualifier_neg_01.zom`
  pin the reported misses: each diagnostics expectation asserts its code and
  location, the source line, the caret, and `CHECK-NOT`s both an internal
  compiler error and an incident fingerprint.
- `tests/conformance/corpus/07-patterns/enum_pat_alias_qualifier_capability_neg_01.zom`
  pins the capability path a qualifier takes when this slice cannot analyse it.
- The remaining corpus and integration fixtures that spelled the dot form were
  respelled; the native exit codes they assert (42, 41, 40) and the reject cases
  are unchanged.
