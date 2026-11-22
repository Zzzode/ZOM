# Concurrency Frontend Surface

## 15.1 Scope

The language surface contains one concurrency expression, `spawn`, and one
concurrency statement, `suspend`. This chapter defines their lexical, parser,
and AST contracts, and the one spawn/join subset the compiler admits to
executable semantics on Linux x86-64.

Exactly one spawn form reaches executable semantics: a zero-modifier
single-argument call-form spawn whose entry is a same-module, non-capturing
`fn(i64) -> i64` with no unsafe block, joined exactly once through the
Move-receiver `Task<i64>::join` method. Every other spelling is either
rejected by the parser or fails closed with the single concurrency
diagnostic `ZOM4095` and a condition-specific note. Capture transfer,
scheduling, cancellation, wake events, synchronization primitives, a general
memory model, and multi-width or multi-argument tasks are not part of the
current contract.

## 15.2 Spawn Expressions

### 15.2.1 Grammar

```ebnf
SpawnExpression ::= 'spawn' SpawnModifier*
                    (SpawnBlockBody | AssignmentExpression)

SpawnModifier ::= 'detached'
                | 'blocking'
                | 'priority' '(' SpawnPriority ')'

SpawnPriority ::= 'high' | 'low'

SpawnBlockBody ::= BlockStatement
```

Modifiers are contextual identifiers after `spawn`. They are separated by
whitespace; a comma is not part of the recursive-parser surface. The parser
recognizes only `detached`, `blocking`, and `priority(high|low)` as modifiers.
An unrecognized identifier begins the expression body instead.

Examples:

```zom
let task = spawn compute(1, 2);
let background = spawn detached { work(); };
let io = spawn blocking priority(high) read_sync(path);
```

`spawn` is an expression. When it appears in statement position, the containing
block's expression-statement and final-expression rules determine whether a
trailing semicolon is required.

### 15.2.2 AST Contract

Every accepted form produces `SpawnExpression` with:

- `mod_flags` bit zero set for `detached`;
- `mod_flags` bit one set for `blocking`;
- `priority` equal to `None`, `High`, or `Low`; and
- `body` containing a statement node.

A block body is stored as `BlockStmt`. A non-block expression body is wrapped
in `ExpressionStatement` so the `body` field has one stable statement shape.
Source order and source range are preserved by the ordinary AST contracts.

### 15.2.3 Rejected Forms

The parser rejects malformed modifier calls, including a missing priority
argument and any priority other than `high` or `low`. It also rejects a missing
body and expression bodies that do not satisfy the ordinary expression grammar.

## 15.3 Admitted Spawn And Join

A spawn expression with no modifiers whose body is a single assignment
expression that is a call of a module-level function, with exactly one `i64`
argument, is the admitted spawn form:

```zom
import core::task::{Task};

fn compute(x: i64) -> i64 {
    return x + x;
}

fn entry() -> i64 {
    let task = spawn compute(21);
    let answer = task.join();
    return answer;
}
```

The expression produces a `Task<i64>` handle. A `Task<i64>` is owned, not
`Copy`, and `Linear`: it is consumed exactly once by its Move-receiver `join`
method, which blocks until the task finishes and yields the `i64` result. The
compiler admits the spawned entry only when it is a same-module,
non-capturing `fn(i64) -> i64` whose body contains no unsafe block.

A spawn whose result is discarded does not bind a handle and cannot be joined;
it is rejected. A bound `Task<i64>` that reaches the end of its scope without a
straight-line `join` is rejected, as is a second `join`, a `join` on only one
conditional branch, and a `join` that does not dominate every return.

The task runs as a physical OS thread. The handle names a per-task
control block and stack mapping; its layout and the join completion protocol
are described in the task runtime ABI design note. The native-run driver
executes an admitted spawn/join package end to end on Linux x86-64 with no
pthread or libc startup link.

## 15.4 Retained And Rejected Concurrency Forms

Concurrency forms are rejected in one of three ways.

- The parser rejects `async`, `await`, and malformed modifier calls with
  registered parser diagnostics. These keywords never produce concurrency AST
  nodes.
- The checker rejects a `spawn` that is not the admitted form with `ZOM4095`.
  This covers `detached`, `blocking`, and `priority(...)` modifiers, a block
  body, more than one argument, a non-`i64` argument or result, an entry that
  is capturing, cross-module, or contains an unsafe block, and any non-`Task`
  use of the handle such as a parameter, return type, or aggregate field. Each
  rejection carries a note naming the failed condition.
- The checker rejects an un-joined or double-joined handle and a discarded
  anonymous spawn with `ZOM4095` and the corresponding join-obligation note.

`suspend;` and `suspend until <expr>;` parse into `SuspendStatement` but carry
no scheduling semantics and are rejected before any body fact is produced.
`actor`, `channel`, and other reserved concurrency tokens remain reserved.

## 15.5 Suspend Statements

### 15.5.1 Grammar

```ebnf
SuspendStatement ::= 'suspend' ';'
                   | 'suspend' 'until' Expression ';'
```

The semicolon is required in both forms. `until` is a contextual identifier in
this position. Any other token between `suspend` and the condition is rejected.

Examples:

```zom
suspend;
suspend until ready;
```

### 15.5.2 AST Contract

`suspend;` produces `SuspendStatement` with mode `Bare` and no condition.
`suspend until expression;` produces mode `Until` and stores the expression in
`until_cond`. The parser never produces another suspend mode and always stores
zero in `on_timeout_ms`.

`suspend` is not an expression. Forms such as `let value = suspend;` are not in
the language grammar.

## 15.6 Reserved Concurrency Tokens

`async` and `await` are lexer keywords but are not accepted expression or
declaration forms. They do not produce concurrency AST nodes. `actor` and
`channel` are likewise reserved without a language-level concurrency type
contract.

The recursive parser emits registered parser diagnostics for these forms. The
grammar conformance runner also rejects them. No checker or runtime phase may
interpret a rejected spelling as concurrency semantics.

## 15.7 Conformance

The conformance corpus and integration fixtures cover:

- the admitted zero-modifier single-`i64` spawn and its one `join`, executed
  natively with an asserted exit code on Linux x86-64;
- rejection of an un-joined handle, a repeated join, a conditional-only join, a
  non-dominating join, a discarded anonymous spawn, and a handle that escapes
  as a parameter, return value, or aggregate field;
- rejection of non-`i64` width, multi-argument spawn, block-body spawn, the
  `detached`/`blocking`/`priority(high|low)` modifiers, and unsafe or
  cross-module entries, each with its `ZOM4095` note;
- the runtime abort on induced spawn failure, the task-stack guard-page fault,
  and the trampoline stack-alignment probe in the privileged integration lane;
- block and expression spawn bodies and modifier AST retention in the grammar
  runner; and
- bare and `until` suspend statements and the reserved `async`/`await` forms.
