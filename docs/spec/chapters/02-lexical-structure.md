# Lexical Structure

The lexical structure of Zom defines how sequences of Unicode characters are translated into tokens that form the basic building blocks of the language's syntax.

## Source Files

Zom source code is written in UTF-8 encoded text files with the `.zom` extension. Source files are organized into modules, with each file representing a single module.

## Unicode Support

Zom fully supports Unicode and includes special handling for format-control characters:

- **ZWNJ** (`\u200C`): Zero Width Non-Joiner
- **ZWJ** (`\u200D`): Zero Width Joiner
- **ZWNBSP** (`\uFEFF`): Zero Width No-Break Space (Byte Order Mark)

## Whitespace and Line Terminators

### Whitespace Characters

- **TAB** (`\u0009`): Character Tabulation
- **VT** (`\u000B`): Line Tabulation
- **FF** (`\u000C`): Form Feed
- **Space** (`\u0020`): Regular space character

### Line Terminators

- **LF** (`\u000A`): Line Feed
- **CR** (`\u000D`): Carriage Return
- **LS** (`\u2028`): Line Separator
- **PS** (`\u2029`): Paragraph Separator
- **CRLF** (`\u000D\u000A`): Carriage Return + Line Feed

## Comments

Zom supports two types of comments that are treated as whitespace:

### Single-Line Comments

Single-line comments start with `//` and continue to the end of the line:

```zom
// This is a single-line comment
let x = 42; // Comment at end of line
```

### Multi-Line Comments

Multi-line comments start with `/*` and end with `*/`. They can span multiple lines but cannot be nested:

```zom
/*
 * This is a multi-line comment
 * that spans several lines
 */
let y = 10;

/* Inline comment */ let z = 20;
```

## Identifiers

Identifiers name variables, functions, types, modules, and other program entities.

### Identifier Grammar

```bnf
IdentifierName ::= IdentifierStart IdentifierPart*

IdentifierStart ::= IdentifierStartChar | '\\' UnicodeEscapeSequence

IdentifierPart ::= IdentifierPartChar | '\\' UnicodeEscapeSequence

IdentifierStartChar ::= UnicodeIDStart | '$' | '_'

IdentifierPartChar ::= UnicodeIDContinue | '$' | ZWNJ | ZWJ
```

### Valid Identifier Examples

```zom
// Basic identifiers
myVariable
_private
$temp
UserRecord

// Unicode identifiers
π
α_beta
café
идентификатор

// With escape sequences
\u0041pple  // Same as "Apple"
```

### Identifier Rules

1. Must start with a letter, underscore, or dollar sign
2. Subsequent characters can include digits and Unicode continuation characters
3. Case-sensitive (`myVar` ≠ `MyVar`)
4. Cannot be reserved keywords
5. Unicode escape sequences are allowed

## Keywords

The following identifiers are reserved as keywords and cannot be used as regular identifiers:

### Declaration Keywords

```
class       struct      interface   enum        error
fn         mut         let         const       var
alias
type        module      namespace   package     constructor
init        deinit      get         set         accessor
declare
```

### Control Flow Keywords

```
if          else        match       when        default     case
for         while       do          break       continue
return      throw       try         catch       finally
```

### Type Keywords

```
i8          i16         i32         i64         u8
u16         u32         u64         f32         f64
bool        str         char        null        unit
any
never       object      symbol      bigint      undefined
```

### Literal Keywords

```
true        false
```

### Modifier Keywords

```
public      private     protected   static      abstract
readonly    mutating    async       await       override
immediate   global      unique      out
```

### Operator Keywords

```
as          is          in          of          typeof
keyof       infer       satisfies   asserts     assert
instanceof  new         delete      this        super
raises
```

### Advanced Keywords

```
import      export      from        using       require
with        yield
```

### Concurrency Keywords

```
spawn       scope       suspend     actor       channel     generator
```

Some reserved words are reserved for future language design. If a reserved word has no grammar rule
in the current parser, using it as syntax is a parse error rather than a supported construct.

`mut`, `let`, and `const` deliberately occupy separate declaration roles. `mut` introduces mutable
runtime bindings, `let` introduces immutable runtime bindings, and `const` introduces compile-time
constants. `var` is reserved only so the parser can produce a targeted diagnostic that directs code
to `mut`.

## Literals

Literals represent constant values in source code.

### Null Literal

The `null` literal represents the absence of a value:

```zom
let optional: i32? = null;
let result = someFunction() ?? null;
```

### Boolean Literals

```zom
let isTrue: bool = true;
let isFalse: bool = false;
```

### Numeric Literals

#### Integer Literals

**Decimal Integers:**

```zom
0           // Zero
42          // Positive integer
1_000_000   // With separators for readability
```

**Binary Integers:**

```zom
0b1010      // Binary: 10 in decimal
0B11110000  // Binary: 240 in decimal
0b1111_0000_1111_0000  // With separators
```

**Octal Integers:**

```zom
0o755       // Octal: 493 in decimal
0O1234      // Octal: 668 in decimal
```

**Hexadecimal Integers:**

```zom
0xFF        // Hex: 255 in decimal
0x1A2B      // Hex: 6699 in decimal
0xDEAD_BEEF // With separators
```

**Arbitrary-Precision Integers:**

Appending `n` to any decimal, binary, octal, or hexadecimal integer literal
produces a `bigint` value. The suffix follows the final digit, and separators
remain valid only between digits.

```zom
9_007_199_254_740_993n
0b1111_0000n
0o755n
0xDEAD_BEEFn
```

#### Floating-Point Literals

```zom
3.14159     // Standard decimal notation
.5          // Leading decimal point
2.5e10      // Scientific notation: 2.5 × 10^10
1.0E-9      // Scientific notation: 1.0 × 10^-9
6.022e+23   // Avogadro's number
```

### String Literals

String literals use double quotes. Single quotes are reserved for character
literals. Empty or multi-scalar single-quoted forms are lexical errors.

```zom
"Hello, World!"     // Double-quoted string
"Mixed 'quotes'"    // Mixing quote types
"Escaped \"quotes\"" // Escaped quotes
```

#### Escape Sequences

| Sequence | Meaning |
|----------|----------|
| `\'` | Single quote |
| `\"` | Double quote |
| `\\` | Backslash |
| `\b` | Backspace |
| `\f` | Form feed |
| `\n` | Line feed (newline) |
| `\r` | Carriage return |
| `\t` | Horizontal tab |
| `\v` | Vertical tab |
| `\0` | Null scalar |
| `\xHH` | Hexadecimal ASCII byte `0x00`-`0x7F` (e.g., `\x41` = 'A') |
| `\uHHHH` | Unicode code point (e.g., `\u03C0` = 'π') |
| `\u{H...}` | Extended Unicode scalar: one or more hexadecimal digits, value at most U+10FFFF (e.g., `\u{1F600}`) |

This table is the complete escape set for both string and character literals.
An unlisted escape such as `\q` is a lexical error. The `\0` escape cannot be
followed by a decimal digit; octal escapes are not part of the language.

The `\xHH` form admits only ASCII bytes `0x00` through `0x7F`. Every high-byte
escape with `HH` in `0x80` through `0xFF` is rejected with `ZOM2115`, including
consecutive high-byte escapes that would spell a valid UTF-8 sequence if their
decoded bytes were concatenated (for example `"\xC3\xA9"` and `"\xE2\x82\xAC"`).
Each escape is validated as one ASCII byte, not as a UTF-8 fragment; spell a
non-ASCII scalar directly as UTF-8 or with a Unicode escape.

The Unicode escapes `\uHHHH` and `\u{H...}` admit Unicode scalar values only.
The surrogate range `U+D800` through `U+DFFF` is rejected in both forms with
`ZOM2116`, while values above `U+10FFFF` remain rejected with `ZOM2038`.

The extended `\u{H...}` form accepts one or more hexadecimal digits. Leading
zeros are allowed and do not change the value. The decoded value must fit in
the Unicode scalar range; any value above `U+10FFFF` is rejected with `ZOM2038`
regardless of digit count, including overlong spellings such as
`\u{100000000}` and `\u{10000D800}`, and a wrapped lower value never changes the
diagnostic to `ZOM2116`.

A backslash followed by LF, CRLF, CR, LS, or PS is a line continuation. The
line-terminator sequence contributes no scalar to the literal value. CRLF is
one indivisible line-terminator sequence. A line terminator without a preceding
backslash is a lexical error inside string and character literals.

#### String Examples

```zom
"Line 1\nLine 2"              // Multi-line via escape
"Unicode: \u03C0 ≈ 3.14"      // Unicode characters
"Emoji: \u{1F44D}"            // Extended Unicode
"Path: C:\\Users\\Name"       // Windows path
"Quote: \"Hello\""             // Embedded quotes
```

### Character Literals

Character literals represent single Unicode characters:

```zom
'a'         // ASCII character
'π'         // Unicode character
'\n'        // Escaped newline
'\u03C0'    // Unicode escape
'\u{1F600}' // Extended Unicode emoji
```

### Template Literals

Template literal text is delimited by backticks. `${` enters a substitution
expression, and the matching `}` returns to template text. Braces nested inside
the expression do not end the substitution. Template middle and tail tokens exist
only while a substitution is active, so an ordinary `}` is always punctuation
outside that state. A template escape consumes one following source character;
when that character begins a line continuation, CRLF remains one indivisible
line-terminator sequence. Template `\xHH` escapes admit only ASCII bytes
`0x00`-`0x7F` (`ZOM2115`), and template `\uHHHH`/`\u{HHHHHH}` escapes exclude
surrogates (`ZOM2116`) and values above `U+10FFFF` (`ZOM2038`) under the same
rules as string and character literals.

```zom
`plain text`
`name: ${name}`
`values: ${left}, ${right}`
`a trailing dollar is text: $`
```

## Punctuators and Operators

### Delimiters

```
( )         Parentheses
[ ]         Square brackets
{ }         Curly braces
```

### Punctuation

```
.           Period (member access)
,           Comma (separator)
;           Semicolon (statement terminator)
:           Colon (type annotation, label)
::          Qualified path separator
?           Question mark (optional, conditional)
...         Ellipsis (spread, rest)
#           Attribute introducer
@           Binding-pattern operator
_           Wildcard token
```

### Arithmetic Operators

```
+           Addition
-           Subtraction
*           Multiplication
/           Division
%           Modulo
**          Exponentiation
++          Increment
--          Decrement
```

### Comparison Operators

```
==          Equality
!=          Inequality
===         Strict equality
!==         Strict inequality
<           Less than
>           Greater than
<=          Less than or equal
>=          Greater than or equal
```

### Logical Operators

```
&&          Logical AND
||          Logical OR
!           Logical NOT
```

### Bitwise Operators

```
&           Bitwise AND
|           Bitwise OR
^           Bitwise XOR
~           Bitwise NOT
<<          Left shift
>>          Right shift
>>>         Unsigned right shift
```

### Assignment Operators

```
=           Simple assignment
+=          Addition assignment
-=          Subtraction assignment
*=          Multiplication assignment
/=          Division assignment
%=          Modulo assignment
**=         Exponentiation assignment
&=          Bitwise AND assignment
|=          Bitwise OR assignment
^=          Bitwise XOR assignment
<<=         Left shift assignment
>>=         Right shift assignment
>>>=        Unsigned right shift assignment
&&=         Logical AND assignment
||=         Logical OR assignment
??=         Null coalescing assignment
```

### Special Operators

```
?.          Optional chaining
??          Null coalescing
?!          Error propagation
!!          Force unwrap
?:          Error default (single token)
->          Arrow (function return type)
=>          Rocket (match arms)
```
