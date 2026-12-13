# Foreign Declarations And Unsafe Blocks

An extern block declares symbols supplied by the linker. The compiler checks
direct C calls and emits references to the declared symbols in native objects.
The caller supplies matching definitions at link time.

## 18.1 Extern Blocks

An extern block groups foreign function and variable declarations:

```ebnf
ExternBlockDeclaration ::= 'extern' AbiLiteral? '{' ExternItem* '}'
AbiLiteral             ::= '"C"' | '"Cdecl"' | '"system"' | '"zom-cdecl"'
ExternItem              ::= ExternFunctionDeclaration
                          | ExternVariableDeclaration
ExternFunctionDeclaration ::= 'fn' Identifier FunctionSignature ';'
ExternVariableDeclaration ::= 'variable' Identifier ':' TypeExpression ';'
```

When `AbiLiteral` is omitted, the AST records `Cdecl`. The parser maps `"C"`
and `"Cdecl"` to `Cdecl`, `"system"` to `Stdcall`, and `"zom-cdecl"` to
`ZomNative`. The checker admits the Cdecl convention. It diagnoses other recognized
conventions and foreign variables with `ZOM4127`. An unknown ABI literal
produces `ZOM2091 UnknownExternAbi`.

```zom
extern "C" {
    fn inspect(value: *const i32) -> i32;
    fn record(value: *const i32);
}

fn read(value: &i32) -> i32 {
    let ptr = value as *const i32;
    return unsafe { inspect(ptr) };
}
```

Extern functions require a terminating semicolon. Each symbol is an ASCII C
identifier outside the reserved `__zom_` prefix. A function takes up to 64
fixed parameters with no defaults or `raises` clause. The admitted value types
are `bool`, `char` (a 32-bit Unicode scalar), fixed-width signed and unsigned
integers of 8, 16, 32 or 64 bits, `f32`, `f64`, and `*const` or `*mut` pointers
to these types, including pointers to pointers. A unit result is a C void
return. Direct reference parameters and results lack a verified borrowing
contract and produce `ZOM4084`. The same diagnostic covers a named region
in an extern reference such as `&'r i32`. Other unsupported signatures,
including strings and aggregates, produce `ZOM4127`.

## 18.2 Unsafe Block Expressions

An unsafe block is an expression containing a block body.

```ebnf
UnsafeBlockExpression ::= 'unsafe' BlockStatement
```

A direct external call, raw pointer dereference or pointer reinterpretation
requires an enclosing `unsafe` block. An unacknowledged operation produces
`ZOM4069`. The innermost enclosing block acknowledges each operation in
evaluation order, including operations in arguments. This acknowledgement
ends on every exit from the block. Move, borrow and linear-resource checks
remain in force. Raw pointers carry no verified lifetime. The caller must
uphold the foreign function's memory and representation requirements.

## 18.3 AST Contract

The current AST uses these nodes:

| Node | Purpose |
|---|---|
| `ExternBlock` | ABI plus the ordered extern item list |
| `ExternDecl` | Foreign function name, ABI, parameters, return type, and raises type |
| `ExternVarDecl` | Foreign variable name, type, ABI, and mutability fact |
| `UnsafeBlockExpr` | Unsafe block body |

Every accepted extern item is represented by one of these nodes. The frontend
does not create placeholder nodes for unsupported foreign declarations.

## 18.4 Current Boundary

Foreign aggregate layout, variadic calls, foreign function values, exported
extern blocks and unwinding across the C boundary are outside this subset.
