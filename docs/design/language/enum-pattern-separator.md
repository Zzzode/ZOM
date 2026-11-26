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

1. **A three-segment enum pattern is an internal compiler error.** The checker's
   `enumPatternVariantShape` requires exactly two path segments
   (`compiler/checker/body/body-checker.cc`), and the exhaustiveness pre-pass
   converts a missing shape into `MissingRequiredFact` instead of a capability
   drain. Probe: `when Inner::Color::Red => ...` exits 1 with

   ```
   error: internal compiler error
   note: phase: checker
   note: incident: 5e7b22d0356dcf86536294f234ff085e
   ```

   This predates the separator change. The dot spelling of the same path is now
   caught earlier, at parse time, by `ZOM2113`; the double-colon spelling reaches
   the checker. It is easier to reach now because a qualified enum name such as
   `core::ordering::Ordering::Less` looks like the natural way to write an
   imported variant, and because the `ZOM2113` hint for a multi-segment path now
   names exactly that spelling. Fixing this belongs to the checker: the
   exhaustiveness pre-pass must drain the owning definition as a capability gap
   instead of raising an invariant.
2. **The qualified record-variant pattern has no separator rule.** A brace form
   with a type path (`Shape.Rect { w, h }`) parses with either separator and
   then drains as unsupported. RFC 0049 item 3 owns that construct; when it
   lands it must choose one separator, and `::` is the choice consistent with
   this note.
3. **A root-qualified pattern is unreachable.** `::Color::Red` does not parse,
   because pattern parsing requires an identifier as the first pattern token.
4. **The grammar oracle and the parser disagree on mixed separators.** The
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
- The remaining corpus and integration fixtures that spelled the dot form were
  respelled; the native exit codes they assert (42, 41, 40) and the reject cases
  are unchanged.
