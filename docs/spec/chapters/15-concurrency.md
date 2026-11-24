# Concurrency Frontend Surface

## 15.1 Scope

The language surface contains one concurrency expression, `spawn`, and one
concurrency statement, `suspend`. This chapter defines their lexical, parser,
and AST contracts, and the one spawn/join subset the compiler admits to
executable semantics on Linux x86-64.

Exactly one spawn form reaches executable semantics: a zero-modifier
single-argument call-form spawn whose entry is a same-module, non-capturing
`fn(i64) -> i64` with no unsafe block, joined exactly once through the
Move-receiver `Task<i64>::join` method, in the combined shape described in
section 15.3. The spawn argument may be a scalar literal, a callable parameter,
or an owner-local seed. Every other spelling is either rejected by the parser,
rejected by surface admission or the checker with `ZOM4095`, or admitted by the
checker but not yet lowered (`ZOM4099`). Capture transfer, scheduling,
cancellation, wake events, synchronization primitives, a general memory model,
and multi-width or multi-argument tasks are not part of the current contract.

## 15.2 Spawn Expressions

### 15.2.1 Grammar

```ebnf
SpawnStatement ::= 'spawn' SpawnModifierList? (SpawnBlockStatement | Expression) ';'?
SpawnExpression ::= 'spawn' SpawnModifierList? (SpawnBlockStatement | AssignmentExpression)

SpawnModifierList ::= SpawnModifier+

SpawnModifier ::= 'detached'
                | 'blocking'
                | 'priority' '(' SpawnPriority ')'

SpawnPriority ::= 'high' | 'low'

SpawnBlockStatement ::= '{' StatementList? Expression? '}'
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

The admitted spawn form is a zero-modifier keyword spawn whose inner call names
a same-module `fn(i64) -> i64` and passes exactly one `i64` argument. The
argument is currently a local bound from a literal initializer, and the spawn
and its single `join` are consecutive statements followed by a return of the
join result:

```zom
import core::task::{Task};

fn compute(x: i64) -> i64 {
    return x + x;
}

fn entry() -> i64 {
    let seed: i64 = 21;
    let task = spawn compute(seed);
    let answer = task.join();
    return answer;
}
```

Only this combined shape is lowered to executable code in the current slice.
The argument may be a scalar literal, a callable parameter, or an owner local
seeded by a leading `let`; the leading seed statement is then omitted, giving
the three-statement form

```zom
fn entry() -> i64 {
    let task = spawn compute(21);
    let answer = task.join();
    return answer;
}
```

Natively executable programs keep the two-function module shape: the
argument-less spawn caller becomes the reserved entry and the spawned entry is
the module's second function. A receiverless inherent method body with this
combined shape takes the same path and lowers to the reserved entry. A
parameter-taking caller is admitted through the frontend, the checked facts, and
the semantic HIR, but it does not reach executable code because it lowers to a
parameterized symbol rather than the reserved entry, and no module lowering
covers a program with a separate entry function. More than one spawn in a
function and a spawn inside a method that takes a receiver are admitted by the
checker but not yet lowered; they fail closed with the capability diagnostic
`ZOM4099` rather than producing code. A spawn whose
argument form is not one of the three admitted forms, or whose body layout is
not the combined shape, is a compiler capability limit, not a language-level
guarantee.

The expression produces a `Task<i64>` handle. A `Task<i64>` is owned, not
`Copy`, and `Linear`: it is consumed exactly once by its Move-receiver `join`
method, which blocks until the task finishes and yields the `i64` result. The
compiler admits the spawned entry only when it is a same-module,
non-capturing `fn(i64) -> i64` whose body contains no unsafe block.

A spawn whose result is discarded does not bind a handle and cannot be joined;
it is rejected. A bound `Task<i64>` that reaches the end of its scope without a
straight-line `join` is rejected, as is a second `join`, a `join` in a
conditional or match branch, and a `join` that does not dominate every return.

The task runs as a physical OS thread. The handle names a per-task
control block and stack mapping; its layout and the join completion protocol
are described in the task runtime ABI design note. The native-run driver
executes an admitted spawn/join package end to end on Linux x86-64 with no
pthread or libc startup link.

## 15.4 Retained And Rejected Concurrency Forms

Concurrency forms are rejected at one of four stages.

- The parser rejects `async`, `await`, and malformed modifier calls with
  registered parser diagnostics. These keywords never produce concurrency AST
  nodes.
- Surface admission rejects a `spawn` that is not the admitted call form with
  `ZOM4095`: the `detached`, `blocking`, and `priority(...)` modifiers, a block
  body, and a call with zero or more than one argument. These rejections carry
  no note.
- The checker whitelist rejects a spawn entry that is not a receiverless,
  same-module, non-capturing `fn(i64) -> i64` with no unsafe block with
  `ZOM4095` and the `ZOM4147` note. A spawn argument whose value type is not
  `i64` is an ordinary argument-type mismatch reported as `ZOM4009`.
- The checker join-once pre-pass rejects an un-joined, repeated, branch-only,
  non-dominating, or escaping handle, and a discarded anonymous spawn, with
  `ZOM4095` and a condition-specific `ZOM4140`-`ZOM4149` note.

A `Task<i64>` used as a callable parameter is a join-once handle crossing a
call boundary and is rejected with `ZOM4095`. A `Task<i64>` named in other
signature positions (a function return type or an aggregate field) is not
currently admitted as a user-named type and is rejected by ordinary type-name
resolution (`ZOM4120`) or a later capability drain.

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

## 15.7 Scope Expressions

### 15.7.1 Grammar

```
ScopeExpression ::= 'scope' ScopeBlock
ScopeBlock ::= '{' StatementList? Expression? '}'
```

`scope` is a hard keyword. The block is value-bearing: a final expression
without a trailing semicolon is the value of the scope expression, and the same
shape is shared with `SpawnBlockStatement`.

### 15.7.2 AST Contract

`ScopeExpression` carries one `BlockStmt` body. The node is produced at the
`scope` keyword and spans the whole expression.

### 15.7.3 Implemented Semantics

The parser accepts the form and publishes the node. The surface admission gate
admits the expression, and the checker types the block as a nested statement
scope, so diagnostics inside the block, including an ordinary type mismatch such
as `let bad: i64 = true;`, are reported normally.

The value of a scope expression is its block's trailing expression type, and
`unit` when the block has no trailing expression. A scope whose value type
disagrees with the binding annotation is an ordinary type mismatch reported at
the scope.

A task spawned inside a scope block must be joined inside that block. The
checker counts joins of the handle in straight-line scope code and reports
`ZOM4157` at the handle when the count is not exactly one, and at the escaping
reference when the handle is read outside the scope or across a `return`, struct
literal, object literal, assignment, or call. The obligation is lexical, derived
from the AST parent chain and the binder's handle inventory, so no checker region
is consulted. Until a scope registry exists that can join the remaining children
at scope exit, the checker requires the explicit join inside the scope; this is
stricter than the final rule, which rejects only a handle that escapes the scope
without entering the registry.

A scope in a value position lowers into the enclosing function body. Each
leading statement of the block must be a `let` whose initializer is a scalar
literal or a call to an identifier; the block's trailing expression is
classified by the same rules as any other binding initializer, so a scalar
literal, an identifier naming one of the block's bindings, and a primitive
binary over those bindings all lower. The block's bindings become ordinary
locals of the enclosing body under their own binder identity, the trailing
expression initializes the local the scope is bound to, and the scope adds no
runtime effect. A function of that shape reaches code generation and executes
natively on Linux x86-64 under `zomc run`, with its returned `i32` as the
process exit status. A called value is admitted only in the call-then-computed
form the body slice lowers: `scope { let x: T = f(); x }`, which only copies the
called local, stays outside every lowering.

A scope in statement position contributes no value, so it lowers by splicing its
block's statements into the enclosing body in source order, with no runtime
effect of its own. Bindings declared inside the block become ordinary locals of
the enclosing body under their own binder identity, and assignments to enclosing
mutable locals are emitted in the order they appear, so their effect is visible
to the statements that follow the scope. A statement-position block is admitted
when it does not end in a bare value expression: a trailing value would have to
be dropped, and the body slice has no drop for it. Nested statement-position
scopes are expanded recursively, and a value-position scope and a
statement-position scope may occur in the same body.

A function of any of these shapes reaches code generation and executes natively
on Linux x86-64 under `zomc run`, with its returned `i32` as the process exit
status.

Not implemented, and failing closed with `ZOM4099`: a nested scope in value
position, a statement-position block that ends in a bare value, a
statement-position scope inside an unsafe block, a value-position block outside
the shape above (a binding initializer that is neither a scalar literal nor a
call), and runtime scope semantics. The dynamic fan-out registry, the scope-exit
child join, and capture transfer remain blocked on the RFC 0063 slice that admits
a dynamic task registry. No phase may interpret a scope as concurrency semantics
before those stages land.

## 15.8 Conformance

The conformance corpus, unit tests, and integration fixtures cover:

- the admitted zero-modifier single-`i64` spawn in the combined shape with an
  owner-local seed, executed natively with an asserted exit code on Linux
  x86-64;
- the admitted literal-argument spawn in the same combined shape, executed
  natively with an asserted exit code on Linux x86-64;
- the same combined shape inside a receiverless inherent method body, executed
  natively with an asserted exit code on Linux x86-64;
- rejection of an un-joined handle, a repeated join, a discarded anonymous
  spawn, a non-`i64` entry, and a multi-argument spawn, each asserted by a
  conformance fixture;
- join-once rejections for a parameter handle, a returned handle, a
  field-stored handle, a conditional-only join, and a non-dominating join,
  asserted by checker unit tests;
- rejection of an unsafe or capturing spawn entry with the `ZOM4147` note,
  asserted by checker unit tests;
- an i32-to-i32 entry rejected with `ZOM4095` and the `ZOM4147` note, asserted
  by the native-run reject case;
- the runtime abort on induced spawn failure, the task-stack guard-page fault,
  the task illegal-instruction trap, and the trampoline stack-alignment probe,
  asserted by the runtime integration tests; and
- block and expression spawn bodies and modifier AST retention in the grammar
  runner, and bare and `until` suspend statements and the reserved
  `async`/`await` forms; and
- the scope form in the grammar runner and the AST runner, the scope body typed
  as a nested statement scope, the scope value taken from the block's trailing
  expression, and the child-join obligation in both the satisfied and the
  unjoined shape;
- a value-position scope with an identifier value, executed natively with an
  asserted exit code on Linux x86-64;
- a value-position scope with a computed value, executed natively with an
  asserted exit code on Linux x86-64;
- a value-position scope whose leading binding is call-initialized and feeds the
  computed value, executed natively with an asserted exit code on Linux x86-64;
- a value-position scope with a literal value, compiled by the conformance
  runner;
- a statement-position scope whose block binds a local and writes an enclosing
  mutable local, executed natively with an asserted exit code on Linux x86-64;
- nested statement-position scopes expanded in source order, executed natively
  with an asserted exit code on Linux x86-64;
- a value-position scope and a statement-position scope in one body, executed
  natively with an asserted exit code on Linux x86-64; and
- a value-position scope outside the admitted block shape, a nested
  value-position scope, and a statement-position scope whose block ends in a
  bare value, each rejected with the capability diagnostic by the conformance
  runner.
