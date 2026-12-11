# Patterns

A pattern tests the structure of a value, binds names, or both. Match
statements and expressions share the same pattern syntax and coverage rules.
An arm's bindings are in scope in its guard and body.

## Literals and Bindings

Boolean, integer, and character literal patterns compare against the
scrutinee of the corresponding type. A bare identifier binds the value.
The wildcard `_` matches any value and introduces no binding.

```zom
let score = match (key) {
    when 'a' => 1;
    when 'b' => 2;
    when other if isSpecial(other) => 3;
    when _ => 0;
};
```

A successful binding copies a value with verified `Copy` evidence and moves
other values. Testing a pattern or failing a guard leaves its source
available to subsequent arms.

## Destructuring

A tuple pattern matches the corresponding elements in order. A named
structure pattern matches the fields named in the pattern. A shorthand
field such as `x` binds the field's value to the name `x`. The form
`x: pattern` matches the field with an explicit subpattern.

```zom
let score = match (point) {
    when Point { x: 0, y } => y;
    when Point { x, y } => x + y;
};
```

Enum patterns spell the qualified variant path with `::`. A unit variant
has no payload patterns. A variant with a payload takes a pattern for each
of its payload fields in declaration order. Tuple, structure, and enum
patterns can contain nested patterns.

```zom
enum Reading { Missing, Measurement((bool, i32)) }

fn score(value: Reading) -> i32 {
    return match (value) {
        when Reading::Missing => 0;
        when Reading::Measurement((true, measurement)) => measurement;
        when Reading::Measurement((false, _)) => 1;
    };
}
```

## Exhaustiveness

An exhaustive match covers every possible value of the scrutinee. An
unguarded identifier, wildcard, or `default` covers the entire remaining
domain. A boolean match without a catch-all must cover both values. An enum
match without one must cover each variant and the full range of its payload
patterns. Tuple and structure patterns cover the combinations of their
component patterns. Open types such as integers and characters need an
unguarded catch-all for the part of the domain under consideration.

A guarded arm does not contribute to coverage, even when its guard is
constant. A non-exhaustive match produces `ZOM4022`. A guard with a type
other than `bool` produces `ZOM4045`.
