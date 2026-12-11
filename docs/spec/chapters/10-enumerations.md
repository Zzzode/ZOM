# Enumerations

Enumerations define types with a fixed set of named values, optionally with associated data.

### Simple Enums

```zom
enum Direction {
    North,
    South,
    East,
    West
}

enum Status {
    Pending = 0,
    InProgress = 1,
    Completed = 2,
    Failed = 3
}
```

### Discriminants

Every enum variant has an integer discriminant. A variant without an explicit
discriminant takes its zero-based source index within the enum (`North` is `0`,
`South` is `1`, and so on). An explicit discriminant is written
`Variant = <integer-literal>` and overrides the source index:

```zom
enum Color { Red = 10, Green = 20, Blue = 30 }
```

Only integer-literal discriminants are admitted. A general const-expression
discriminant (`Red = 1 + 9`) parses but has no admitted semantic contract yet
and is rejected with `ZOM4128` (explicit enum discriminants are not supported
yet).

### Enums with Associated Values

```zom
enum Result<T, E> {
    Success(T),
    Failure(E)
}

enum Option<T> {
    Some(T),
    None
}

enum Message {
    Text(str),
    Image(str, i32, i32),
    Video(str, f64),
    Audio(str, f64)
}
```

### Variant Value Expressions

A qualified unit-variant reference `EnumName::VariantName` is an expression
that yields the variant's discriminant as an integer constant:

```zom
enum Color { Red, Green, Blue }

fn entry() -> i32 {
    let c: Color = Color::Red;   // c holds the discriminant 0
    let r: i32 = 41;
    return r;
}
```

The base must be a bare identifier naming the enum type; the checker resolves
the binding and the variant discriminant (explicit when declared, otherwise the
zero-based source index). A qualified reference to a tuple variant
(`Result::Ok`) is a constructor path, not a value — see the next section.

### Tuple Variant Construction

A tuple variant is constructed by calling its qualified path with the variant
fields as arguments:

```zom
enum Result { Ok(i32), Err(i32) }

fn entry() -> i32 {
    let r: Result = Result::Ok(41);
    let a: i32 = 40;
    let answer: i32 = a + 1;
    return answer;
}
```

The arguments are evaluated once in source order. The resulting value has the
enum type and stores the selected variant and its payload.

### Pattern Matching with Enums

Match a unit variant by its qualified path. To destructure a payload variant,
write its qualified path followed by one pattern per payload field. Each
payload pattern can itself destructure a tuple, structure, or enum.

```zom
enum Message { Idle, Frame(i32, (bool, i32)) }

fn size(message: Message) -> i32 {
    return match (message) {
        when Message::Idle => 0;
        when Message::Frame(header, (true, payload)) => header + payload;
        when Message::Frame(header, (false, _)) => header;
    };
}
```

All enum variants and every payload combination must be covered by the
unguarded arms or by an unguarded catch-all. See
[Ch.07 Patterns](07-patterns.md#exhaustiveness).
