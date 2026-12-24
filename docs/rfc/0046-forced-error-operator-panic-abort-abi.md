---
rfc: 46
title: Forced Error Operator Panic Abort ABI
type: compiler
status: ACCEPTED
author: ZOM Compiler Team
review-manager: rfc
required-owners: [rfc, error-system, ir-backend, runtime-memory, concurrency, spec-audit, verification]
approvers: [rfc, error-system, ir-backend, runtime-memory, concurrency, spec-audit, verification]
created: 2026-08-24
updated: 2026-12-24
area: compiler
requires: [5, 6, 10, 60, 69]
supersedes: []
superseded-by: []
discussion: docs/rfc/tracking/0046-forced-error-operator-panic-abort-abi-review.md#discussion-record
decision: docs/rfc/tracking/0046-forced-error-operator-panic-abort-abi-review.md#decision-record
implementation: TBD
tracking-issue: docs/rfc/tracking/0046-forced-error-operator-panic-abort-abi-review.md
---

# RFC 0046: Forced Error Operator Panic Abort ABI

## Summary

This RFC pins down the concrete abort-mode panic contract for the two forced
error operators, `expr!!` (forced unwrap) and `expr as! T` (forced checked
cast). RFC 0006 defines the target-independent panic boundary skeleton
(`__zom_panic`, `PanicInfoView`, panic-strategy selection) and states that the
first implementation is abort-only, but it does not implement the runtime panic
functions and does not fix the observable process contract. This RFC fills that
gap for the abort strategy only: the exact runtime symbol an operator panic
calls, how `PanicInfoView` maps onto the C11 `ZomPanicInfo` carrier for
`ForcedUnwrap` and `ForcedCast`, the deterministic single-line abort record
written to standard error, the process exit code, and the "no unwinding, no
recovery, no cleanup" guarantee. It defines no new syntax, no new checker
diagnostics, and no unwind behavior.

This document is a reviewable target contract, not a claim that the target
behavior is already implemented. At baseline `c42257e1` (the merged PR #106
head), the repository already carries an interim abort shim that differs from
the target contract in observable ways:

- `runtime/panic.h:27-58` already defines `ZomPanicKind` as `uint8_t` with
  discriminants `0..7`, `ZomSourceSpan`, and `ZomPanicInfo`, and declares
  `__zom_panic` and `__zom_abort_panic`.
- `runtime/panic.c:28-94` renders the legacy `panic(kind=...)` record with
  repeated `write`/`_write` calls, using underscore kind names and including
  `bytes=`, `message=`, and `task=` fields; it then runs
  `ZOM_FLUSH_HOST_COVERAGE()` and calls `abort()`, producing `SIGABRT` rather
  than exit code `101`.
- `compiler/lir/lir-panic-lowering.cc:23,96-152` lowers only `!!` (kind `0`),
  zero-initializes the `ZomPanicInfo` aggregate so `message`, `payload`,
  `backtrace`, and `taskId` remain null or `0`, and calls `__zom_panic`.
- `as!` has no `ForcedCast` lowering yet. At `c42257e1`,
  `CastMode::ForcedChecked` exists only as a schema/codec value
  (`compiler/checker/inference/checked-facts.h:306`; the canonical codec
  range admits it at `compiler/checker/inference/checked-facts-codec.cc:935`)
  and has zero checker producers: all three `CheckedCastFact` construction
  sites in `compiler/checker/body/body-expressions.cc:703-704,773-775,801-803`
  write `CastMode::Guaranteed`, and validation requires `Guaranteed` at
  `compiler/checker/inference/checked-facts-validation.cc:510,1247` and fails
  closed otherwise. The existing integer `as!` fixture
  `tests/conformance/corpus/04-expressions/as_force_pos_56.zom` is recorded as
  `Guaranteed`/`IntegerNarrowChecked`, and pointer or float `as!` inputs are
  rejected (`compiler/checker/body/body-expressions.cc:671,739-741`). HIR keeps
  only `CastMode::Guaranteed` casts
  (`compiler/hir/build/recursive-hir-expressions.cc:111-114`), Built MIR has
  only `MirUnreachableKind::ForcedUnwrapPanic`
  (`compiler/mir/built-mir.h:630-637`), and LIR dispatches only that kind
  (`compiler/lir/lir-drop-lowerer.cc:696-697`).

The target contract frozen here replaces that shim in one pre-1.0 cutover:
append `ZOM_PANIC_FORCED_CAST = 8` while keeping `0..7` unchanged, map
`ZomPanicInfo` fields exactly, render one deterministic line
`zom: panic: <kind>: <file>:<line>:<column>: <detail>\n` into a fixed stack
buffer with an output-side hard budget under a process-wide atomic spin lock,
and terminate immediately with exit code `101`: direct `exit_group(101)` via
`zomExitGroup(101)` on Linux (main thread and raw-clone tasks alike), `_Exit(101)`
on non-Linux POSIX, and `_exit(101)` on Windows. The implementation is split
into G3.1 (abort renderer, exit code `101`, and existing test migration) and
G3.2 (`as!` `ForcedCast` lowering and end-to-end native verification) in the
Implementation Plan below.

## Motivation

RFC 0006 proves that `expr!!` and `expr as! T` are well typed, assigns each a
panic kind (`ForcedUnwrap`, `ForcedCast`), and declares that each failure edge
calls `__zom_panic` with a call-scoped `PanicInfoView`. It then explicitly
leaves the runtime panic functions unimplemented and describes only that the
"first implementation is abort-only."

That leaves three concrete questions unanswered for an implementer who wants to
complete the abort path:

1. When `expr!!` hits its error branch, what does the process print, and on
   which stream, and with what exit status? The baseline shim answers this with
   a legacy `panic(kind=...)` line and `SIGABRT`, which is not the target
   contract and is not portable to process-status assertions.
2. `as!` has no residual payload, so its `PanicInfoView` cannot borrow one. The
   forced-cast message must instead render the canonical source and target type
   display. The exact, deterministic text is not defined anywhere, and the
   baseline has no forced-cast lowering at all.
3. Under `panic = "abort"`, is any cleanup or unwinding attempted before the
   process terminates? RFC 0006 says abort and unwind share cleanup rules in
   general, but the abort-first contract must state precisely what an operator
   panic does so it is testable without a full unwinder, and it must state the
   boundary against the accepted G4 normal-path drop glue in RFC 0069.

These are observable, hard-to-reverse contracts: a test suite, an FFI host, and
a CI lane will all depend on the exact exit code and message shape. They must be
frozen on the real baseline before G3.1 and G3.2 are implemented, not discovered
after.

## Goals

- Define the concrete abort-mode behavior for `ForcedUnwrap` and `ForcedCast`
  panic sites originated by `!!` and `as!`.
- Preserve the existing `ZomPanicKind` discriminants `0..7` and add
  `ZOM_PANIC_FORCED_CAST = 8` so the C runtime, LIR lowering, and runtime unit
  tests stay synchronized.
- Fix the C11 `ZomPanicInfo` layout and the exact mapping from RFC 0006's
  logical `PanicInfoView`, including null and out-of-range defensive fallbacks.
- Fix the deterministic single-line standard-error record, the stable `<kind>`
  tokens for every `ZomPanicKind`, the bounded formatting rules, and the
  process-wide single-writer discipline.
- Fix the process exit status for an uncaught operator panic under
  `panic = "abort"` at `101`, consistent with the RFC 0006 main-boundary rule,
  and require immediate termination that runs no user cleanup.
- State the "no unwinding, no user-observable recovery" guarantee for the abort
  strategy and its boundary against RFC 0069 G4 drop glue and future G3 unwind.
- Define the verification evidence required before this RFC can move to
  `ACCEPTED` and `LANDED`.

## Non-Goals

- This RFC does not change the `!!` or `as!` syntax, precedence, or parsing.
- This RFC does not change or add checker diagnostics; `ZOM4026` and the RFC
  0005 `CheckedCastFact` rules are unchanged.
- This RFC does not define the unwind strategy, `catch_unwind`, FFI unwind
  containment, or backtrace symbolization; those remain RFC 0006 contracts.
- This RFC does not define the error-union in-memory layout, tag assignment, or
  the target ABI manifest; those remain RFC 0006 and RFC 0010 contracts.
- This RFC does not implement the target abort renderer or the missing `as!`
  lowering in this document; implementation is G3.1 and G3.2.
- This RFC does not cover `panic!`, `todo!`, `unreachable!`, assertion, bounds,
  or overflow panic kinds except to fix their stable kind tokens, shared abort
  layout, and shared exit code `101`.
- This RFC does not change RFC 0069 G4 normal-path drop glue, vtable drop
  thunks, or landing-pad scope.

## Prior Art

Rust `panic = "abort"` prints a single diagnostic line to standard error of the
form `thread '<name>' panicked at <location>:\n<message>`, then terminates the
process; a panic that reaches the default runtime returns exit code `101`.
Force-unwrap of `Option`/`Result` (`.unwrap()`) and a failed checked downcast
both route through this same panic machinery. ZOM should copy the fixed exit
code, the single-writer standard-error contract, and the "location plus
message" shape, while keeping ZOM's own operator-specific message wording.

Swift traps on `Optional` force-unwrap of `nil` and on a failed `as!` dynamic
cast by calling into the runtime, printing a fatal-error message such as
`Fatal error: Unexpectedly found nil while unwrapping an Optional value`, and
terminating via an illegal instruction. ZOM should copy the separation of the
two operator failure messages and the immediate, non-recoverable termination,
while using a deterministic ASCII message and a defined exit code rather than a
signal-only contract.

Zig has no unwinding: a failed `orelse unreachable`, an out-of-bounds access, or
`@panic` calls the installed panic handler, prints a message, and aborts. ZOM
should copy the "abort with a printed message, no stack unwinding" model as the
first, simplest strategy and gate any unwinding behind separate capability
evidence, exactly as RFC 0006 already requires.

C++ turns an escaping exception or a `noexcept` violation into `std::terminate`,
which calls `abort()` and raises `SIGABRT`. ZOM should copy the guarantee that
the abort path performs no user cleanup, but should replace the C++ default of a
terse, implementation-defined message with a defined, testable message layout.
POSIX `_Exit` and Windows `_exit` are the mature immediate-termination
primitives that skip `atexit` hooks and stdio flushing; Linux raw-clone tasks
with a shared creator TLS pointer instead require the bare `exit_group` syscall
so termination and stderr output never depend on libc TLS state.

## Guide-Level Explanation

User-visible source behavior does not change. A program that force-unwraps a
checked error union still writes `!!` exactly as
`docs/spec/chapters/11-error-handling.md` specifies, and a program that
force-casts a value still writes `as!` exactly as
`docs/spec/chapters/03-types.md` and `docs/spec/chapters/04-expressions.md`
specify.

```zom
fn parse_port(text: str) -> u16 {
    // If parsing yields the residual (error) alternative, this aborts.
    return text.to_u16()!!;
}

fn as_widget(node: Node) -> Widget {
    // If the runtime kind is not Widget, this aborts.
    return node as! Widget;
}
```

Under the target `panic = "abort"` contract (the only strategy this RFC
covers), when the error or failed-cast branch is taken:

- The runtime writes exactly one diagnostic record to standard error, as one
  line terminated by a newline, using a single write-class call under a
  process-wide panic lock.
- For `!!`, the record names the `forced-unwrap` kind, the operator source
  location, and `residual = <payload-summary>`; until a lowering-side residual
  summary producer exists, the fixed fallback is
  `residual = <panic payload unavailable>`.
- For `as!`, the record names the `forced-cast` kind, the operator source
  location, and `cast <source-type> as! <target-type>`, using the canonical
  RFC 0005 type display. There is no residual payload to show.
- The process then terminates immediately with exit code `101`.
- No `catch_unwind` boundary can observe the panic, because abort does not
  unwind. No user-defined cleanup, drop glue, `atexit` hook, or stdio buffer
  flush runs after the panic entry point is called.

A developer debugging a crash can rely on the exit code and the message prefix
being stable across targets, so a test can assert them directly. The baseline
at `c42257e1` still prints the legacy `panic(kind=...)` line and terminates via
`SIGABRT`; G3.1 replaces that behavior and migrates the tests and fixtures
listed in Compatibility And Rollout.

## Reference-Level Design

### Baseline Status And Target Contract

The baseline at `c42257e1` is the reference for the delta this RFC freezes:

| Concern | Baseline at `c42257e1` | Target contract |
|---|---|---|
| `ZomPanicKind` | `uint8_t`, `0..7` (`runtime/panic.h:27-37`) | `0..7` unchanged; append `ZOM_PANIC_FORCED_CAST = 8` |
| C carrier | `ZomPanicInfo` with lazy zeroed tail (`runtime/panic.h:47-54`) | Same C11 layout; every field has a defined mapping and fallback |
| Record | `panic(kind=..., file=..., line=..., column=..., bytes=..., message=..., task=...)` via repeated writes (`runtime/panic.c:28-86`) | `zom: panic: <kind>: <file>:<line>:<column>: <detail>\n` via one 8,192-byte stack buffer with an output-side hard budget and one atomic write-class call under a process-wide lock |
| Termination | `abort()` after coverage flush (`runtime/panic.c:90-94`), `SIGABRT` | Linux: direct `exit_group(101)` via `zomExitGroup(101)` for main and raw-clone tasks; non-Linux POSIX: `_Exit(101)`; Windows: `_exit(101)`; hosted coverage flush only off the raw-clone test path |
| `!!` lowering | Implemented in `compiler/lir/lir-panic-lowering.cc:96-152`; kind `0`; `message`, `payload`, `backtrace`, `taskId` zeroed | Same call shape; fields populated per the mapping below; payload summary supplied when available, otherwise fixed fallback |
| `as!` lowering | Not implemented. `CastMode::ForcedChecked` exists only in schema/codec (`compiler/checker/inference/checked-facts.h:306`, `checked-facts-codec.cc:935`); zero checker producers; all `CheckedCastFact` construction sites write `Guaranteed` (`compiler/checker/body/body-expressions.cc:703-704,773-775,801-803`); validation admits only `Guaranteed` (`checked-facts-validation.cc:510,1247`); HIR rejects non-`Guaranteed` (`compiler/hir/build/recursive-hir-expressions.cc:111-114`) | G3.2, only after RFC 0005 delivers `ForcedChecked` production and validator admission, adds kind `8` and `cast <source> as! <target>` |
| Cleanup | No unwind; `abort()` runs no user cleanup | No user destructor, drop glue, `atexit` hook, or stdio flush; G3 unwind reuses RFC 0069 G4 glue |

The runtime entry shape and verifier contract already exist and are kept:
`runtime/panic.h:57-58` declares `void __zom_panic(const ZomPanicInfo*)` and
`void __zom_abort_panic(const ZomPanicInfo*)` as non-returning;
`compiler/lir/verify/lir-verifier.cc:37-48` pins the runtime declaration to
`void(ptr)` and `RuntimePanicSignatureMismatch = 0x1b` in
`compiler/lir/verify/lir-verifier.h:89-91`;
`compiler/lir/verify/lir-verifier.cc:68-76` includes both symbols in the closed
runtime domain; and `compiler/backend/llvm/llvm-c-abi.cc:518-523` attaches
LLVM's `NoReturn` attribute to both declarations.

### Scope And Preconditions

This design applies only when the selected crate panic strategy is
`panic = "abort"`, as validated by the RFC 0006 pre-lowering capability check
against the RFC 0010 target profile. It consumes, and never re-derives:

- the RFC 0005 verified error-union shape for `!!` and, for G3.2, the RFC 0005
  `CheckedCastFact` with mode `ForcedChecked`; at `c42257e1` `ForcedChecked`
  has zero checker producers and validation admits only `Guaranteed`, so RFC
  0005 delivery is an explicit prerequisite for G3.2 (see RFC 0005 Prerequisite
  For G3.2 below);
- the RFC 0006 `PanicInfoView` structure, `__zom_panic` entry point, 4,096-byte
  residual summary bound, and exit code `101` main-boundary rule;
- the RFC 0010 `TargetSpecId` and panic-strategy tag;
- RFC 0060's whole-process task termination and no-independent-TLS task
  runtime constraints;
- RFC 0069's accepted G4 normal-path drop glue contract as the sole cleanup
  semantics source for any future unwind landing pads.

At the reviewed baseline, `PackagePanicStrategy` is defined at
`compiler/target/registered-target-selection.h:29` and `BackendPanicStrategy`
is defined at `compiler/target/target-registry.h:31`;
`compiler/target/target-registry.cc:445-460` verifies a selected package
strategy against a matching backend specification.
`tools/zomc/zomc-host-target.cc:179-180` registers only
`BackendPanicStrategy::Abort` specifications, and
`tools/zomc/zomc-emit.cc:240-242` rejects `--panic unwind` with the
`panic-unwind-unsupported` operational failure. `panic = "unwind"` remains
fail-closed and out of scope.

Missing, stale, or inconsistent facts are compiler invariant failures, not user
diagnostics.

### RFC 0005 Prerequisite For G3.2

At `c42257e1`, `CastMode::ForcedChecked` exists only as a schema/codec value:
`compiler/checker/inference/checked-facts.h:306` declares it, and the canonical
codec range at `compiler/checker/inference/checked-facts-codec.cc:935` admits
it, but there is no checker producer. All three `CheckedCastFact` construction
sites in `compiler/checker/body/body-expressions.cc:703-704,773-775,801-803`
write `CastMode::Guaranteed`. The verifier requires `CastMode::Guaranteed` at
`compiler/checker/inference/checked-facts-validation.cc:510,1247` and fails
closed otherwise. The existing integer forced-cast fixture
`tests/conformance/corpus/04-expressions/as_force_pos_56.zom` is therefore
recorded as `Guaranteed`/`IntegerNarrowChecked`, while pointer and float `as!`
inputs are rejected (`compiler/checker/body/body-expressions.cc:671,739-741`).
RFC 0005 remains `IMPLEMENTING` and has not yet delivered `ForcedChecked`
production for `as!`.

G3.2's HIR/MIR/LIR `ForcedCast` panic lowering therefore depends on RFC 0005
(`binder-checker`) first delivering both:

1. checker production of `CastMode::ForcedChecked` for legal `as!` checked
   casts; and
2. `checked-facts-validation.cc:510,1247` admission of `ForcedChecked` for the
   legal checked-cast kinds, with illegal combinations still fail-closed.

This RFC does not change RFC 0005 checker rules and does not modify any
`compiler/checker/**` file; it consumes the resulting immutable
`CheckedCastFact` read-only. `compiler/checker/**` is intentionally absent from
Repository Impact for that reason.

### Panic Dispatch For The Two Operators

```mermaid
flowchart TD
    U["expr!! error branch"] --> V1["build ZomPanicInfo (kind = ForcedUnwrap)"]
    C["expr as! T failure branch"] --> V2["build ZomPanicInfo (kind = ForcedCast)"]
    V1 --> P["__zom_panic(info)"]
    V2 --> P
    P --> S{"crate panic strategy"}
    S -->|abort| A["format one record, write stderr once under panic lock"]
    A --> X["exit_group(101) on Linux / _Exit(101) / _exit(101)"]
    S -->|unwind| G["RFC 0006 unwind path (out of scope here)"]
```

Under abort, `__zom_panic` renders the record and terminates. It performs no
stack unwinding and runs no user destructors after entry. This matches the RFC
0006 rule that `__zom_catch_unwind` cannot catch under `panic = "abort"`.
At baseline only the `!!` branch of this diagram is lowered; the `as!` branch is
G3.2 scope.

### `ZomPanicKind` Discriminants

`ZomPanicKind` remains a `uint8_t` typedef. Discriminants `0..7` are locked to
their existing values for source and ABI compatibility and `8` is appended
after `ZOM_PANIC_RUNTIME`; no existing value moves or gains a new meaning.

| Value | Enumerator | Target `<kind>` token |
|---|---|---|
| `0` | `ZOM_PANIC_FORCED_UNWRAP` | `forced-unwrap` |
| `1` | `ZOM_PANIC_EXPLICIT` | `explicit-panic` |
| `2` | `ZOM_PANIC_UNREACHABLE` | `unreachable` |
| `3` | `ZOM_PANIC_TODO` | `todo` |
| `4` | `ZOM_PANIC_ASSERTION` | `assertion` |
| `5` | `ZOM_PANIC_BOUNDS` | `bounds` |
| `6` | `ZOM_PANIC_OVERFLOW` | `overflow` |
| `7` | `ZOM_PANIC_RUNTIME` | `runtime` |
| `8` | `ZOM_PANIC_FORCED_CAST` | `forced-cast` |

Other kinds keep their existing semantic names, with `explicit_panic` normalized
to `explicit-panic` under the same hyphenated token rule. There is no
dual-format compatibility mode: the legacy underscore tokens from
`runtime/panic.c:61-66` are replaced in the same G3.1 cutover. An out-of-range
`kind` (`> 8`) is defensively clamped to `ZOM_PANIC_RUNTIME` (`7`) and rendered
as `runtime`, preserving the baseline clamp rule at `runtime/panic.c:68`; a null
`info` pointer uses the baseline-style fallback (`kind = ZOM_PANIC_RUNTIME`,
zeroed span and pointers, `taskId = 0`, seen at `runtime/panic.c:60,67`).

The following three files must stay synchronized in every change:

- `runtime/panic.h`: `typedef uint8_t ZomPanicKind` and explicit or sequential
  enum values `0..8`; `tests/unittests/runtime/panic-test.cc` pins
  `sizeof(ZomPanicKind) == 1` and every value.
- `compiler/lir/lir-panic-lowering.cc`: `kForcedUnwrapPanicKind = 0`
  (`:23`) and `kForcedCastPanicKind = 8` (added in G3.1; consumed by G3.2
  lowering), because this LIR translation unit does not include the C runtime
  header and mirrors the dispatch tags with named constants.
- `tests/unittests/runtime/panic-test.cc`: discriminant assertions and kind
  token expectations cover `0..8` plus the out-of-range fallback.

### `ZomPanicInfo` C11 Layout And `PanicInfoView` Mapping

RFC 0006's call-scoped borrowed `PanicInfoView` is realized in the C11 runtime
as the value pointed to by `const ZomPanicInfo*`. The field order and types in
`runtime/panic.h:27-54` are normative:

```c
typedef uint8_t ZomPanicKind;

typedef struct ZomSourceSpan {
  const char* file;
  uint32_t line;
  uint32_t column;
  uint32_t byteStart;
  uint32_t byteEnd;
} ZomSourceSpan;

typedef struct ZomPanicInfo {
  ZomPanicKind kind;
  ZomSourceSpan span;
  const char* message;
  const void* payload;
  const void* backtrace;
  uint64_t taskId;
} ZomPanicInfo;
```

The layout follows standard C11 struct alignment and padding rules; no packing
attributes are used. LIR builds the corresponding aggregate with the same
field order and carrier widths (`compiler/lir/lir-panic-lowering.cc:26-53`):
`kind` as `i8`, `file` as pointer, `line`/`column`/`byteStart`/`byteEnd` as
`i32`, `message`/`payload`/`backtrace` as pointer, and `taskId` as `i64`.

The exact field mapping is:

| `PanicInfoView` component | `ZomPanicInfo` field | Contract |
|---|---|---|
| panic kind | `kind` (`uint8_t`) | Logical `ForcedUnwrap` is `0`; `ForcedCast` is `8`. Unknown values are clamped to `ZOM_PANIC_RUNTIME` (`7`). |
| source file | `span.file` (`const char*`) | Borrowed NUL-terminated UTF-8 path valid only for the call; `NULL` renders as `<unknown>`. |
| line, column | `span.line`, `span.column` (`uint32_t`) | 1-based source coordinates computed by the existing LIR `panicLocation` byte scan (`compiler/lir/lir-panic-lowering.cc:55-84`); `0` means unknown. |
| byte span | `span.byteStart`, `span.byteEnd` (`uint32_t`) | Retained in the struct for ABI and future backtrace ownership; the target line does not print them. Inverted ranges are still passed as unsigned values and do not affect rendering. |
| optional message | `message` (`const char*`) | Borrowed NUL-terminated UTF-8 string, or `NULL`. For `ForcedCast`, lowering sets the canonical RFC 0005 type display `"<source-type> as! <target-type>"`. For other kinds, it is the optional detail text. |
| borrowed residual debug view | `payload` (`const void*`) | For `ForcedUnwrap`, a borrowed NUL-terminated UTF-8 residual debug-summary view (not the raw residual value), valid only for the call, or `NULL` when absent or formatting failed. For `ForcedCast` and other kinds, `NULL`. The runtime never stores or owns it. |
| borrowed backtrace view | `backtrace` (`const void*`) | Abort-first lowering sets `NULL`; the runtime never dereferences or renders it in this contract. Existing callers that pass an opaque pointer do not change rendering. |
| task/thread identity | `taskId` (`uint64_t`) | Scalar runtime task identity when one is available; `0` means unavailable. The abort renderer does not perform runtime lookup and does not print `taskId` in the target line. |

Defensive fallbacks are part of the ABI:

- `info == NULL` substitutes a fallback record with `kind = ZOM_PANIC_RUNTIME`
  (`7`), an all-zero span (file `NULL`, line/column/byte span `0`), all
  pointers `NULL`, and `taskId = 0`.
- `kind > ZOM_PANIC_FORCED_CAST` (`8`) clamps to `ZOM_PANIC_RUNTIME` (`7`).
- `span.file == NULL` renders `<unknown>`; `line` and `column` render their
  unsigned decimal values, including `0`.
- A `NULL` or empty message/payload input is treated as absent and uses the
  fixed fallback `<panic payload unavailable>` where a detail is required.
- The caller guarantees that borrowed pointers remain valid for the dynamic
  call, per RFC 0006; the runtime never retains any pointer after termination.

### Abort Message Layout And Rendering Rules

Under abort, the runtime writes exactly one record to the process standard-error
stream (file descriptor `2`) as a single atomic write-class call of UTF-8 bytes
terminated by one newline. The record is ASCII except for file, message, and
payload-summary bytes copied verbatim as UTF-8. The layout is:

```text
zom: panic: <kind>: <file>:<line>:<column>: <detail>
```

Field rules:

- `<kind>` is the fixed ASCII token from the discriminant table above. No other
  spelling is emitted.
- `<file>` is `span.file`, or `<unknown>` when `span.file == NULL`. A present
  empty string renders as an empty `<file>` component.
- `<line>` and `<column>` are unsigned base-10 decimal integers with no
  leading zeros except the single digit `0`.
- `<detail>` depends on the clamped kind:
  - `forced-unwrap`: `residual = <payload-summary>`. `<payload-summary>` is the
    bounded UTF-8 debug view from `payload`. If `payload` is `NULL`, empty, or
    its formatting failed, `<detail>` is the fixed ASCII string
    `residual = <panic payload unavailable>`.
  - `forced-cast`: `cast <source-type> as! <target-type>`, using the canonical
    RFC 0005 type display. Lowering carries `"<source-type> as! <target-type>"`
    in `message`; the renderer prepends `cast `. If `message` is `NULL`, empty,
    or formatting failed, `<detail>` is `cast <panic payload unavailable>`.
  - all other kinds: `message` when non-`NULL` and non-empty, otherwise the
    fixed ASCII string `<panic payload unavailable>`.

Single-line and bounded output rules:

- The renderer builds the whole record, including CR/LF escape expansion and
  the trailing newline, inside one fixed 8,192-byte stack buffer. No heap
  allocation, no libc `stdio`, and no independent TLS state are used.
- Budgets are enforced in output-byte space, not input-byte space:
  - One byte is reserved for the trailing newline. The fixed skeleton is
    written first and never truncated: `zom: panic: ` (12 bytes), the longest
    kind token (`explicit-panic`, 14 bytes), `: ` (2 bytes), `:` + up to 10
    decimal line digits + `:` + up to 10 decimal column digits + `: ` (24
    bytes), and the longest kind-specific detail prefix (`residual = `, 11
    bytes). The fixed skeleton including the reserved newline is at most 64
    output bytes.
  - The `<file>` component is scanned and escaped one UTF-8 scalar at a time
    into an output budget of at most 1,024 bytes. A copied CR or LF consumes
    two output bytes (`\r` or `\n`), is written atomically, and is never split.
  - After `<file>`, the coordinates, and the kind-specific detail prefix are
    written, the detail output budget is the remaining buffer capacity minus
    the one reserved newline byte. The renderer scans at most 4,096 input bytes
    of the detail source (the RFC 0006 residual-summary input bound), stopping
    before a multi-byte scalar that would cross that input cap, and writes each
    UTF-8 scalar only when its escaped output length fits in the remaining
    detail output budget. If a scalar or its two-byte CR/LF escape does not fit,
    detail output stops before it at a UTF-8 scalar boundary.
- Therefore any input is strictly bounded by the 8,192-byte buffer: the
  worst-case output is exactly 8,192 bytes (`64` fixed skeleton including
  newline + at most `1,024` file output + at most `7,104` detail output =
  `8,192`). A 4,096-byte residual of all CR/LF bytes (which would expand to
  8,192 escaped bytes) and a 1,024-byte all-CRLF path still truncate inside the
  buffer at valid UTF-8 scalar and escape boundaries, never produce a partial
  escape, and always end with exactly one newline.
- Borrowed file, message, and payload bytes are copied verbatim as UTF-8 except
  that CR (`0x0d`) and LF (`0x0a`) bytes are rendered as the two-byte ASCII
  escapes `\r` and `\n`; the output-side accounting above charges those two
  bytes against the component and total budgets.
- Nothing is written to standard output. Write errors (`EPIPE`, `EBADF`, partial
  writes, or `EINTR`) do not change the termination contract: retries on
  `EINTR`/partial completion continue under the lock, and the process still
  terminates with exit code `101` even if stderr cannot be written.

Concurrency safety:

- The runtime owns a single process-wide static atomic spin lock, in the style
  of the raw-task lock at `runtime/task/task-linux.c:99-112`
  (`__atomic_exchange_n` acquire, `__atomic_store_n` release). It does not use
  a libc mutex, thread-local storage, or any lock requiring an independent TLS
  block, because Linux raw-clone tasks share the creator's TLS pointer without
  an independent TLS block (`runtime/task/task-linux.c:96-98,192-193`;
  RFC 0060).
- The thread formats into its own stack buffer, acquires the process-wide panic
  lock, and performs the single atomic write-class call while holding the lock.
  On Linux that call is the direct raw syscall
  `zomSyscall3(ZOM_SYS_WRITE, 2, ...)` from `runtime/syscall/syscall.h` with
  `-ZOM_EINTR` and partial-return retry, not libc `write`, because libc
  `write` writes the shared creator TLS `errno` in raw-clone tasks; the same
  raw path covers the main thread and raw-clone tasks. Non-Linux POSIX uses
  `write(STDERR_FILENO, ...)` and Windows uses `_write(2, ...)`, still under
  the lock with `EINTR`/partial retry. A concurrent panic spins on the same
  static lock until the process terminates; the first panicking thread does not
  release the lock because it exits the process.
- The panic path and its lock are non-reentrant and not async-signal-safe.
  Same-thread reentry and calls from asynchronous signal handlers or fault
  contexts are prohibited; signal handlers and fault contexts must not call
  `__zom_panic` or `__zom_abort_panic` (RFC 0065 keeps CPU-fault signals
  fatal). The renderer calls no user code, allocator, stdio, or callback, so it
  creates no intentional reentrancy point; once the lock is acquired it writes
  and immediately terminates the process, so waiting threads cannot remain
  hung.

### Process Termination

After the record write attempt, the abort path terminates the process with exit
code `101`. This is the same status RFC 0006 assigns to an uncaught panic at
the `main` boundary, so a forced-operator panic in any frame and an uncaught
panic that reaches `main` are indistinguishable by exit code, which is the
intended contract.

Termination uses the immediate primitive:

- Linux, with one implementation covering the main thread and concurrent
  raw-clone tasks: the direct bare syscall `exit_group(101)` via the existing
  `zomExitGroup(101)` (`runtime/syscall/syscall.h:93-95`,
  `ZOM_SYS_EXIT_GROUP`). It must never call libc `_Exit`, `_exit`, or `exit` on
  the Linux panic path, because raw-clone tasks share the creator's TLS pointer
  without an independent TLS block and libc exit paths may touch TLS, stdio, or
  `atexit` state. It must never route to thread-only `SYS_exit`;
  `zomExitGroup(101)` terminates the whole thread group with status `101` for
  both main and raw-clone callers.
- Non-Linux POSIX: `_Exit(101)` (standard C11 `_Exit`, no `atexit` handlers, no
  stdio flushing, no user destructors).
- Windows: `_exit(101)`.

The abort path must not call `__zom_runtime_exit`. `runtime/process.c:10-15`
implements that symbol with `exit(status)` after `ZOM_FLUSH_HOST_COVERAGE()`;
`exit()` runs registered `atexit` user hooks and flushes user stdio buffers,
which violates the "no user cleanup" abort guarantee. The abort path writes its
record directly to the stderr file descriptor and flushes no user stream.

Under `ZOM_RUNTIME_HOST_COVERAGE_TEST` (defined for the instrumented
`runtime_coverage` archive in `tests/unittests/runtime/CMakeLists.txt:2-17`),
the abort path calls `ZOM_FLUSH_HOST_COVERAGE()` immediately before termination
only on the hosted non-raw-clone path. On Linux, gate the flush with the
existing `zomTaskCurrentThreadIsRaw()` predicate (`runtime/task/task.h`,
available when the Linux raw-task runtime is linked): a raw-clone task skips
the flush, so `__llvm_profile_write_file` and libc stdio/TLS state are never
touched in raw-clone context. Non-Linux hosted test builds have no raw-clone
task runtime and flush on the normal test path. Coverage flushing is test
instrumentation, not user cleanup.

Non-reentrancy and signal boundary: the renderer and its process-wide spin lock
are non-reentrant and not async-signal-safe. Same-thread reentry or calling
`__zom_panic`/`__zom_abort_panic` from an asynchronous signal handler or fault
context is outside this contract and prohibited. No user code, allocator, or
stdio runs while holding the lock; the lock holder immediately ends the process
through `exit_group(101)` on Linux or `_Exit(101)`/`_exit(101)` elsewhere, so a
waiter cannot remain hung after the write.

Linux raw-clone task constraint: per RFC 0060
(`docs/rfc/0060-concurrent-task-spawn-runtime.md:380-413`, section Task
termination and panic semantics), a task panic must never be routed to
thread-only `SYS_exit`; termination is whole-process. Main-thread and raw-clone
panics use the same direct syscall `write(2)` and the same direct
`zomExitGroup(101)` termination primitive. The existing raw abort path in
`runtime/task/task-linux.c:75-84` likewise uses `zomExitGroup`, with its
separate spawn/join failure status `70`; this RFC fixes panic exit `101` and
does not change status `70`. G3.1 adds an isolated Linux raw-clone panic test in
`tests/unittests/runtime/task-runtime-integration.cc` (`task-runtime-integration`)
that triggers `!!`/`__zom_panic` from a raw-clone task and asserts whole-process
exit `101`, the canonical single-line stderr record, and that `join` does not
return and its result slot is not read.

### Runtime Symbol Contract

The two operators call the RFC 0006 `__zom_panic(info: PanicInfoView) -> never`
entry point. In C11 terms that is:

```c
ZOM_PANIC_NORETURN void __zom_panic(const ZomPanicInfo* info);
ZOM_PANIC_NORETURN void __zom_abort_panic(const ZomPanicInfo* info);
```

This RFC introduces no new runtime symbol. Under `panic = "abort"`,
`__zom_panic` and `__zom_abort_panic` render the same target record and
terminate with exit code `101`; `__zom_panic` does not tail-call
`__zom_begin_panic_unwind`. The `never` return type lets lowering treat both
operator failure edges as diverging, so no post-panic block is emitted on the
failure edge. LIR lowering emits the existing `ExternCall` to `__zom_panic`
with one pointer argument addressing the `ZomPanicInfo` aggregate and ends the
continuation block in `Unreachable` (`compiler/lir/lir-panic-lowering.cc:134-150`).
The LIR verifier continues to require the `void(ptr)` declaration, and LLVM
continues to emit a non-returning call immediately followed by `unreachable`
(`compiler/backend/llvm/llvm-c-abi.cc:518-523`).

Lowering field population by operator:

- `!!` (`ForcedUnwrap`): set `kind = 0`, `span` from the operator span, copy the
  logical file name, leave `message = NULL`, supply the borrowed residual
  summary in `payload` when available (otherwise `NULL`), `backtrace = NULL`,
  and `taskId = 0` unless the runtime supplies a verified identity. The baseline
  zero-initialization at `compiler/lir/lir-panic-lowering.cc:109` already leaves
  the absent fields NULL; G3.1 keeps that fallback when no summary producer is
  wired.
- `as!` (`ForcedCast`): set `kind = 8`, `span` from the cast operator span,
  copy the logical file name, set `message` to the canonical
  `"<source-type> as! <target-type>"` display, set `payload = NULL`,
  `backtrace = NULL`, and `taskId` as above. Lowering must not reinterpret an
  `OptionalChecked` cast as forced or synthesize a residual payload view.

### Boundary With G4 Drop Glue And G3 Unwind

RFC 0069 (status `ACCEPTED` on 2026-12-24; merged baseline `c42257e1` includes
the G4.2 work and its Built MIR test fix) freezes all-shape non-unwind drop glue
and the runtime drop ABI for normal-path cleanup. Under the abort strategy this
RFC freezes the opposite guarantee: entering `__zom_panic` and terminating
through `zomExitGroup(101)` on Linux or `_Exit(101)`/`_exit(101)` elsewhere
executes no user destructor, no declared `deinit`, no
structured builtin drop glue, and no vtable drop thunk. RFC 0069's G3 interface
clause is explicit that under the current abort-only panic contract panic
performs no cleanup.

When G3 later introduces unwind landing pads, those landing pads must invoke the
same RFC 0069 G4 logical drop actions: declared `deinit` only under the
authoritative whole-aggregate coverage proof, structured builtin descent, and
vtable `drop_in_place` thunks for owned existentials. G3 must not define a
second cleanup semantics, and RFC 0069's verifiers keep unwind edges out of the
admitted flow subset until G3 extends them. This RFC governs only the abort
strategy; it adds no landing pad, no `MirCallTerminator::unwindTarget` behavior,
and no parallel cleanup path.

## Repository Impact

| Area | Paths | Owner |
|---|---|---|
| RFC governance | `docs/rfc/0046-forced-error-operator-panic-abort-abi.md`, `docs/rfc/tracking/0046-forced-error-operator-panic-abort-abi-review.md`, `docs/rfc/README.md` | `rfc` |
| Forced-operator panic documentation and spec alignment | `docs/spec/chapters/11-error-handling.md` | `error-system` |
| Forced-operator lowering, panic ABI carrier, LIR verification, LLVM declaration, target selection, and CLI wiring | `compiler/hir/build/recursive-hir-expressions.cc`, `compiler/mir/built-mir.h`, `compiler/mir/build/recursive-mir-errors.cc`, `compiler/lir/lir-panic-lowering.cc`, `compiler/lir/lir-drop-lowerer.cc`, `compiler/lir/lir-function-lowerer-internal.h`, `compiler/lir/verify/lir-verifier.h`, `compiler/lir/verify/lir-verifier.cc`, `compiler/backend/llvm/llvm-c-abi.cc`, `compiler/target/target-registry.h`, `compiler/target/target-registry.cc`, `tools/zomc/zomc-host-target.cc`, `tools/zomc/zomc-emit.cc`, `tools/zomc/zomc-native.cc` | `ir-backend` |
| Runtime abort renderer, immediate termination primitive, Linux raw syscall I/O, coverage flush, and allocator panic caller | `runtime/panic.h`, `runtime/panic.c`, `runtime/process.c`, `runtime/host-coverage.h`, `runtime/syscall/syscall.h`, `runtime/alloc.c`, `runtime/CMakeLists.txt` | `runtime-memory` |
| Raw-clone whole-process panic termination and no-independent-TLS constraints | `runtime/task/task-linux.c`, `runtime/task/task-darwin.c`, `runtime/task/task.h` | `concurrency` |
| Design notes and task-list alignment | `docs/design/ir/lir.md`, `docs/design/ir/task-runtime-abi.md`, `docs/design/remaining-work-task-list.md`, `docs/plan/2026-q4.md` | `spec-audit` |
| Runtime unit tests, raw-clone integration test, native fixtures, ABI checks, and CI evidence | `tests/unittests/runtime/panic-test.cc`, `tests/unittests/runtime/alloc-test.cc`, `tests/unittests/runtime/CMakeLists.txt`, `tests/unittests/runtime/runtime-c-abi.c`, `tests/unittests/runtime/task-runtime-integration.cc`, `tests/tools/check-error-panic.py`, `tests/tools/check-native-run.py`, `tests/integration/error-panic/src/main.zom`, `tests/integration/error-panic/Zom.toml`, `tests/CMakeLists.txt`, `tests/unittests/compiler/lir/mir-to-lir-test.cc`, `tests/unittests/compiler/lir/lir-verifier-test.cc`, `tests/unittests/compiler/backend/llvm-translation-test.cc`, `tests/unittests/compiler/artifact/publication/executable-inspector-test.cc`, `tests/conformance/expectations/hir/11-error/error_unwrap_lowering_pos_18.check`, `.github/workflows/CI.yml` | `verification` |

`compiler/checker/**` is intentionally not listed in this table: at `c42257e1`
it holds only the existing `CheckedCastFact` schema/codec and `Guaranteed`-only
validation; the `ForcedChecked` producer and validator admission are RFC 0005
(`binder-checker`) prerequisite work, and this RFC consumes the resulting
immutable facts read-only without modifying any checker source.

## Security And Safety Impact

The abort path is a fail-closed contract. It terminates the process rather than
continuing after a proven-invalid state (a residual where a success value was
required, or a value of the wrong runtime kind), which is the safe default for a
programmer fault.

Memory safety: the `!!` residual debug summary view is a borrow that is valid
only for the dynamic call to `__zom_panic`, matching the RFC 0006 lifetime rule;
the runtime copies at most its bounded prefix into a stack buffer and must not
store the pointer. The `as!` path carries no payload borrow, removing a class of
use-after-free risk for that operator. No heap allocation occurs in the panic
path, so a panic cannot fail through allocator recursion or out-of-memory.

Information exposure: the residual payload summary and message are written to
standard error and are bounded and truncated per the RFC 0006 summary rule, so a
large or sensitive payload cannot produce unbounded output. The forced-cast
message exposes only canonical type names, not values, and the record never
includes a backtrace or task identity.

Concurrency safety: the process-wide atomic spin lock plus single write-class
call prevents two concurrent panics from interleaving partial records. The
lock is static process memory and requires no TLS. On Linux the write uses the
direct raw syscall `write(2)` and termination uses direct `zomExitGroup(101)`,
so neither depends on libc TLS, `errno`, stdio, or an independent TLS block;
the same path is safe for main-thread and raw-clone tasks sharing the creator's
TLS pointer (`runtime/task/task-linux.c:96-98,192-193`). On Linux raw-clone
tasks termination is whole-process `exit_group(101)`, never thread-only
`SYS_exit`; an uncaught panic therefore cannot leave a joiner reading an
unwritten result slot. The panic path is non-reentrant and not async-signal-safe;
signal handlers and fault contexts must not call it (RFC 0065 keeps CPU-fault
signals fatal). The abort path does not unwind, so it cannot run user cleanup
concurrently with termination.

Termination safety: `zomExitGroup(101)` on Linux, `_Exit(101)` on non-Linux
POSIX, and `_exit(101)` on Windows avoid executing `atexit` user hooks or
flushing user stdio buffers during a fault, removing a class of re-entrant user
code and deadlock risk. Coverage-only flushing is compiled in only for the
`ZOM_RUNTIME_HOST_COVERAGE_TEST` build and is skipped for Linux raw-clone tasks
so libc profile/stdio/TLS state is never touched there.

## Drawbacks And Risks

- Fixing the exact message layout now constrains later cosmetic changes; tests
  that assert the full line will need updating if the layout changes. The blast
  radius is limited to conformance expectations under `docs` and tests.
- Replacing the baseline `panic(kind=...)` + `SIGABRT` shim is an observable
  pre-1.0 breaking change for the runtime tests, `error-panic`, and
  `native-run-cli`; all listed tests and fixtures must migrate in the same G3.1
  change. No dual format or signal fallback is kept.
- Choosing abort-first means no operator panic can be recovered until the
  separate unwind contract lands; a program that wants recovery must be
  restructured to avoid `!!`/`as!`. This is intentional and matches Zig and the
  RFC 0006 phasing.
- Immediate termination (`zomExitGroup(101)` on Linux, `_Exit(101)`/`_exit(101)`
  elsewhere) intentionally skips user `atexit` hooks and user stdio buffer
  flushing, so output buffered by the user before a panic may be lost. That is
  required by the no-user-cleanup guarantee and is preferable to running
  arbitrary user code from a panic path.
- The process-wide spin lock busy-waits if a second panic races the first on
  another thread. The wait is bounded by the first thread's write and immediate
  process exit, and the alternative (libc mutex/TLS or lock-free interleaving)
  is unavailable in raw-clone tasks or violates single-record atomicity.
- The panic path is deliberately non-reentrant and not async-signal-safe.
  Calling it from a signal handler or reentering on the same thread is outside
  the contract; the fix is to keep panic entry points out of signal/fault
  contexts, as RFC 0065 already requires for CPU faults, not to add a recursive
  panic path.
- The residual debug-summary producer for `!!` is not wired in G3.1; until it
  lands, the target line deterministically reports
  `residual = <panic payload unavailable>`. This is the RFC 0006 fixed fallback
  and does not weaken the ABI contract, but it limits diagnostic detail in the
  interim.
- Overlap risk with RFC 0006 is real; this RFC deliberately restricts itself to
  the abort-mode observable contract for two operator kinds and defers every
  other panic concern to RFC 0006 and RFC 0069 to avoid a second, drifting source
  of truth.

## Alternatives Considered

- Signal-only termination (raise `SIGABRT` with no printed record), as C++
  `std::terminate` does by default. Rejected because it gives no actionable
  location or payload and is harder to assert in a portable conformance test.
- Keeping the baseline `panic(kind=...)` multi-write line and `SIGABRT`.
  Rejected because it is not the single-line deterministic contract, can
  interleave across concurrent writers, and conflicts with the RFC 0006 exit
  code `101`. Carrying both formats would violate the repository rule against
  dual compatibility paths.
- Terminating through `__zom_runtime_exit` (`exit(101)`). Rejected because
  `runtime/process.c:10-15` intentionally flushes stdio and runs `atexit`
  handlers for normal program exit, which would run user code during an abort
  and violate the no-cleanup guarantee.
- Calling libc `_Exit(101)` or libc `write` unconditionally on Linux
  raw-clone tasks. Rejected because those tasks share the creator's TLS pointer
  without an independent TLS block (`runtime/task/task-linux.c:96-98,192-193`);
  libc exit/write paths may touch TLS state or `errno`. The Linux contract
  therefore uses the direct raw syscall `write(2)` and direct
  `zomExitGroup(101)` for both main and raw-clone callers.
- A structured machine-readable panic record (JSON on standard error). Rejected
  for the first contract because it adds an encoder dependency in the panic path
  and complicates the single-atomic-write guarantee; a human-readable line is
  the mature default in Rust, Swift, and Zig.
- Distinct exit codes per panic kind. Rejected because it fragments the process
  contract; Rust and the RFC 0006 main boundary both use a single panic exit
  code, and callers that need the kind can read the standard-error record.
- Defining an `as!`-specific runtime symbol separate from `__zom_panic`.
  Rejected because RFC 0006 already routes all panic kinds through one entry
  point; a second symbol would duplicate strategy selection.
- Printing `taskId` or a backtrace in the abort line. Rejected because the
  abort-first contract has no backtrace snapshot, raw-clone tasks have no
  independent TLS to synthesize thread state, and the fixed four-field line
  keeps the record deterministic and bounded. Both remain struct fields for
  future owned-record consumers.
- Including the runtime source kind name in the forced-cast detail. Rejected
  because the checker's canonical `CheckedCastFact` fixes static source and
  target types; runtime kind display belongs to RFC 0005 type-display decisions
  and would make the line depend on a runtime witness.

## Compatibility And Rollout

This is a pre-1.0 design with no released surface to preserve. The rollout
replaces the baseline abort shim (`panic(kind=...)` over multiple writes plus
`SIGABRT`) with the target contract in one G3.1 change, and adds `as!` lowering
in G3.2. No existing behavior is versioned, feature-flagged, or kept as a dual
path.

Migrating from baseline `c42257e1` to the target abort contract requires
updating every existing consumer that observes the old line, `SIGABRT`, or the
old kind spelling in the same G3.1 change:

- `runtime/panic.h`: append `ZOM_PANIC_FORCED_CAST = 8`, keep `0..7` values,
  and replace the `SIGABRT` comment (`runtime/panic.h:56`) with the exit-`101`
  contract.
- `runtime/panic.c`: replace `writeAll`/`writeString`/`writeUint` and
  `reportPanic` (`runtime/panic.c:28-94`) with the 8,192-byte output-side-budget
  renderer, process-wide spin lock, Linux direct syscall `write(2)` and
  `zomExitGroup(101)` path (non-Linux `write`/`_write` and
  `_Exit(101)`/`_exit(101)`), and coverage-test flush only on the non-raw
  hosted test path. `runtime/process.c` stays unchanged.
- `compiler/lir/lir-panic-lowering.cc`: add the synchronized
  `kForcedCastPanicKind = 8` constant alongside `kForcedUnwrapPanicKind = 0`
  (`:23`); G3.1 keeps the existing `!!` field population and NULL payload
  fallback until a summary producer lands.
- `tests/unittests/runtime/panic-test.cc`: replace the legacy expected strings
  (`:99-116,127-164`) and `SIGABRT` assertions (`:66,167-186`) with exit-`101`
  checks, the new kind tokens and table, null/out-of-range fallbacks, truncation
  and single-line rules, and concurrent single-writer coverage; pin
  `ZOM_PANIC_FORCED_CAST == 8`. The old `SIGABRT` blocked/ignored test is
  replaced by a test that the process still exits `101` when `SIGABRT` is
  ignored/blocked (the abort path no longer raises a signal).
- `tests/unittests/runtime/alloc-test.cc`: update `expectAbortsWith` (`:84-121`)
  from the legacy `panic(kind=runtime, ...)` line and `SIGABRT` (`:112-118`) to
  `zom: panic: runtime: <unknown>:0:0: <message>\n` and exit status `101`.
- `tests/tools/check-error-panic.py`: update the expected record and return-code
  check (`:40-45`) from `panic(kind=forced_unwrap, ...)` plus
  `-signal.SIGABRT` to
  `zom: panic: forced-unwrap: main.zom:9:12: residual = <panic payload unavailable>\n`
  with exit code `101` and empty stdout.
- `tests/tools/check-native-run.py`: update `check_panic_case` (`:141-151`)
  from the legacy record plus `"terminated by signal 6."` to exit code `101`
  and the new exact line; G3.2 extends it to accept the forced-cast expected
  line or adds an equivalent forced-cast case.
- `tests/integration/error-panic/src/main.zom`: update the fixture comment
  (`:1-3`) from `SIGABRT` to the target exit-`101` contract. The package manifest
  `tests/integration/error-panic/Zom.toml` and the `error-panic` / `--panic-case`
  wiring in `tests/CMakeLists.txt:186-194,1451-1452` stay, with expectations
  moved into the two tools above.
- `tests/unittests/runtime/runtime-c-abi.c`: keep the header include and add
  compile-time/behavioral coverage for the appended kind if it exercises panic
  metadata; no runtime archive layout change beyond the enum.
- Existing LIR/LLVM inspection tests pinned to the panic declaration
  (`tests/unittests/compiler/lir/mir-to-lir-test.cc`,
  `tests/unittests/compiler/lir/lir-verifier-test.cc`,
  `tests/unittests/compiler/backend/llvm-translation-test.cc`,
  `tests/unittests/compiler/artifact/publication/executable-inspector-test.cc`)
  remain valid in G3.1 because the `__zom_panic(ptr)` declaration and
  `NoReturn` attribute do not change; G3.2 extends them for the forced-cast
  lowering.
- `tests/conformance/expectations/hir/11-error/error_unwrap_lowering_pos_18.check`
  remains valid in G3.1 because Built MIR `ForcedUnwrapPanic` and its byte span
  do not change; any G3.2 MIR decode addition updates the corresponding
  expectations.
- G3.1 also adds the Linux raw-clone panic isolation test in
  `tests/unittests/runtime/task-runtime-integration.cc`
  (`task-runtime-integration`, enabled with
  `ZOM_ENABLE_PRIVILEGED_LINUX_SANDBOX_TESTS=ON` on Linux x86-64 or AArch64)
  and the output-side-budget expansion boundary tests in
  `tests/unittests/runtime/panic-test.cc`.

Design notes that still describe the baseline signal behavior
(`docs/design/ir/lir.md`, `docs/design/ir/task-runtime-abi.md`,
`docs/design/remaining-work-task-list.md`, `docs/plan/2026-q4.md`) are updated
in the same G3.1 implementation change per the Documentation And Teaching Plan.
This review slice modifies only the three RFC/tracking/index files.

Rollback: because this is a single pre-1.0 logical change, reverting the G3.1
commit restores the baseline renderer, tests, and fixtures together; no
persisted artifact or wire format depends on the abort line. G3.2 is independent
and can be reverted separately without affecting G3.1's exit-`101` contract.
There is no compatibility shim to clean up on either rollback.

## Documentation And Teaching Plan

- `docs/spec/chapters/11-error-handling.md`: the chapter currently states at
  `:116-117` that it does not define panic formatting or abort behavior and
  specifies only `?!` and `!!`. Once G3.1 lands, add a normative statement of
  the abort record layout, kind tokens, and exit code `101` for `!!`. The `as!`
  operator's syntax and conversion semantics remain defined by
  `docs/spec/chapters/03-types.md` and `docs/spec/chapters/04-expressions.md`,
  which this RFC references rather than redefines; when G3.2 lands, coordinate
  any forced-cast panic wording in those chapters with RFC 0005 and
  `spec-audit`. No spec change is made while this RFC is unimplemented, so the
  chapter continues to defer panic behavior.
- `docs/design/ir/lir.md`: its `:192-201` note currently describes the baseline
  `ZomPanicInfo` lowering and abort signal; update it when G3.1 replaces the
  renderer and when G3.2 adds `forced-cast` lowering, keeping it limited to the
  live production paths.
- `docs/design/ir/task-runtime-abi.md`: its `:52-66` panic note still says panic
  terminates with `SIGABRT`; update it to the exit-`101` contract and the
  raw-clone whole-process rule in G3.1.
- `docs/design/remaining-work-task-list.md`: update D3/D4 (`:331-344`) and the
  G3 summary (`:446`) from the interim abort shim to the G3.1/G3.2 evidence
  once those slices land.
- `docs/plan/2026-q4.md`: align the G3 plan wording with the accepted abort
  contract and the RFC 0069 G4/G3 boundary when implementation lands.
- Release notes: record the fixed exit code, message prefix, and the migration
  from the legacy `panic(kind=...)`/`SIGABRT` shim when the path lands.

## Operational Readiness

- CI evidence exists and is updated rather than newly invented: the
  `error-panic` CTest entry is registered at `tests/CMakeLists.txt:186-194`
  under the LLVM backend and runtime assets, `native-run-cli` includes the
  error-panic `--panic-case` at `tests/CMakeLists.txt:1451-1452`, and the
  runtime unit tests (`panic-test`, `alloc-test`) are registered in
  `tests/unittests/runtime/CMakeLists.txt:24-27`; the coverage archive compiles
  `ZOM_RUNTIME_HOST_COVERAGE_TEST` at `:2-17`. Ownership of that lane is
  `verification`.
- The target contract makes the existing lanes stricter and deterministic:
  runtime unit tests assert the exact line and exit `101` instead of `SIGABRT`;
  native tests assert the exact line and process exit `101` instead of the
  compiler's signal-termination message.
- No new CLI command, service, or observability endpoint is introduced. `zomc
  run` continues to propagate the child's normal exit status; a panicking child
  now exits `101` normally instead of being reported as `terminated by signal
  6`.
- Performance: the abort path is a single bounded formatting pass plus one
  write and an immediate process exit; it is not on any hot path and needs no
  benchmark gate. The spin lock is uncontended except during concurrent panics,
  which terminate the process.
- Coverage: under the `coverage` preset the runtime test library is instrumented
  with `ZOM_RUNTIME_HOST_COVERAGE_TEST`; on the hosted non-raw-clone path the
  abort path flushes the llvm profile before `zomExitGroup(101)`/`_Exit`, while
  a Linux raw-clone task skips the flush so libc stdio/TLS is never touched
  there. Existing runtime coverage collection continues to observe renderer
  branches (including fallback and error paths).

## Acceptance Criteria

- The target abort contract is defined with fixed message layout, standard-error
  stream, standard-error single-write concurrency discipline, and exit code
  `101`; the baseline `c42257e1` shim is documented honestly as the legacy
  behavior to be replaced, including that `CastMode::ForcedChecked` has zero
  checker producers there and validation admits only `Guaranteed`.
- `ZomPanicKind` retains `0..7` and appends `ZOM_PANIC_FORCED_CAST = 8`; the
  values and tokens are synchronized in `runtime/panic.h`,
  `compiler/lir/lir-panic-lowering.cc`, and
  `tests/unittests/runtime/panic-test.cc`.
- The C11 `ZomPanicInfo` layout and `PanicInfoView` field mapping are fixed,
  including `span.file/line/column/byteStart/byteEnd`, `message`, `payload`,
  `backtrace`, `taskId`, null `info`, and out-of-range `kind` fallbacks.
- The abort record format is exactly
  `zom: panic: <kind>: <file>:<line>:<column>: <detail>\n`, with fixed tokens
  for every kind, no heap/stdio/TLS dependency, a process-wide atomic spin lock,
  and an output-side hard budget inside the 8,192-byte stack buffer: fixed
  skeleton at most 64 output bytes including the reserved newline, `<file>` at
  most 1,024 escaped output bytes, detail output bounded by the remaining
  capacity minus the reserved newline (at most 7,104 escaped output bytes),
  every CR/LF escape counted as two output bytes and never split, and
  truncation only at a UTF-8 scalar or escape boundary. Any input, including a
  4,096-byte all-CR/all-CRLF residual combined with a 1,024-byte all-CRLF path,
  produces at most 8,192 total bytes, valid UTF-8, exactly one trailing newline,
  and the `<panic payload unavailable>` fallback when detail is absent.
- Linux termination uses the direct bare syscall `exit_group(101)` via
  `zomExitGroup(101)` for both the main thread and raw-clone tasks, with stderr
  written by direct raw syscall `write(2)` independent of libc TLS/errno/stdio;
  non-Linux POSIX uses `_Exit(101)` and Windows uses `_exit(101)`; the abort
  path never calls `__zom_runtime_exit` or `exit()`. `ZOM_FLUSH_HOST_COVERAGE()`
  runs only under `ZOM_RUNTIME_HOST_COVERAGE_TEST` on the non-raw-clone hosted
  test path and never touches libc TLS/stdio from a raw-clone task.
- The renderer and its lock are documented as non-reentrant and not
  async-signal-safe; same-thread reentry and signal-handler calls are
  prohibited. A Linux raw-clone task panic isolation test in
  `tests/unittests/runtime/task-runtime-integration.cc`
  (`task-runtime-integration`) asserts whole-process exit `101`, the canonical
  single-line stderr record, and that `join` does not return or read the result
  slot.
- G3.2 `as!` `ForcedCast` lowering is explicitly gated on RFC 0005
  (`binder-checker`) delivering `CastMode::ForcedChecked` production and
  validator admission at `checked-facts-validation.cc:510,1247`; this RFC does
  not modify `compiler/checker/**`.
- Abort-mode entry runs no user destructor, drop glue, or RFC 0069 G4 action;
  the G3 unwind boundary explicitly reuses RFC 0069 G4 drop glue and vtable drop
  thunks without a second cleanup semantics.
- G3.1 lands the runtime renderer, kind append, exit code `101`, output-side
  expansion boundary tests, Linux raw-clone panic test, and migrated
  runtime/tool/fixture tests; G3.2 lands `as!` `ForcedCast` lowering and
  end-to-end native verification after its RFC 0005 prerequisite, with the
  existing CMake presets, CTest labels, coverage/sanitizer lanes, and repository
  gates passing.
- `python3 scripts/check-rfc.py` passes with this RFC indexed and the tracker's
  Proposal SHA-256 matching this file's final bytes.
- All required owners have approved before the RFC moves to `ACCEPTED`.

## Implementation Plan

Baseline already present at `c42257e1` (not to be reimplemented as part of this
slice): the forced-unwrap LIR edge (`compiler/lir/lir-panic-lowering.cc`), the
runtime archive entry points (`runtime/panic.{h,c}`), the LIR verifier signature
check (`compiler/lir/verify/lir-verifier.cc`), the LLVM `NoReturn` attribute
(`compiler/backend/llvm/llvm-c-abi.cc`), the abort-only target registration
(`tools/zomc/zomc-host-target.cc`, `tools/zomc/zomc-emit.cc`), and the existing
baseline `error-panic`/`native-run-cli` lanes. The remaining work is split as
follows.

G3.1 -- target abort renderer, exit code `101`, and existing test migration:

1. In `runtime/panic.h`, keep `ZomPanicKind` as `uint8_t` and `0..7` values
   unchanged; append `ZOM_PANIC_FORCED_CAST = 8` after `ZOM_PANIC_RUNTIME = 7`;
   replace the `SIGABRT` doc comment with the exit-`101` target contract.
2. In `compiler/lir/lir-panic-lowering.cc`, add
   `constexpr uint64_t kForcedCastPanicKind = 8` beside the existing
   `kForcedUnwrapPanicKind = 0` (`:23`) and document the synchronization with
   `runtime/panic.h` and `tests/unittests/runtime/panic-test.cc`. Do not add
   forced-cast lowering here yet; that is G3.2.
3. In `runtime/panic.c`, replace the legacy multi-write `reportPanic` and
   `abort()` path (`:28-94`) with the target renderer:
   - 8,192-byte fixed stack buffer with an output-side hard budget: reserve one
     trailing-newline byte; write the fixed skeleton (`zom: panic: `, kind,
     `: `, `:line:column: `, detail prefix) without truncation; stream `<file>`
     with CR/LF escaping into at most 1,024 output bytes; after writing
     coordinates and detail prefix set the detail output budget to remaining
     capacity minus the reserved newline; scan at most 4,096 detail input
     bytes and append each UTF-8 scalar only when its escaped output length
     (CR/LF `1->2`) fits; truncate only before a complete scalar or escape;
   - no heap allocation, no libc `stdio`, and no independent TLS state;
   - kind token table for `0..8`, out-of-range clamp to `runtime`, null `info`
     fallback, `<unknown>` file fallback, and `<panic payload unavailable>`
     detail fallback;
   - process-wide static atomic spin lock with `__atomic_exchange_n`/
     `__atomic_store_n`; document and enforce the non-reentrant,
     non-async-signal-safe boundary;
   - Linux unified I/O and termination: stderr write is direct raw syscall
     `zomSyscall3(ZOM_SYS_WRITE, 2, ...)` from `runtime/syscall/syscall.h`
     with `-ZOM_EINTR`/partial retry, and termination is direct bare
     `zomExitGroup(101)` (`runtime/syscall/syscall.h:93-95`) for both the main
     thread and raw-clone tasks; never call libc `write`, `_Exit`, `_exit`,
     `exit`, or `SYS_exit` on the Linux panic path;
   - non-Linux POSIX uses `write(STDERR_FILENO, ...)` + `_Exit(101)`; Windows
     uses `_write(2, ...)` + `_exit(101)`; never call `__zom_runtime_exit` or
     `exit()`;
   - `ZOM_FLUSH_HOST_COVERAGE()` only under `ZOM_RUNTIME_HOST_COVERAGE_TEST` on
     the hosted non-raw-clone path: on Linux skip it when
     `zomTaskCurrentThreadIsRaw()` (`runtime/task/task.h`) is true, so
     `__llvm_profile_write_file`, stdio, and libc TLS are never touched in
     raw-clone context;
   - keep `__zom_panic` and `__zom_abort_panic` abort-only and identical in
     observable behavior.
4. Ensure Linux raw-clone termination follows RFC 0060 and add isolated
   coverage: main-thread and raw-clone panics share the single direct-syscall
   `write(2)` + `zomExitGroup(101)` path; never route to thread-only `SYS_exit`.
   Do not change the task spawn/join status `70` or
   `runtime/task/task-linux.c`'s existing failure semantics. Add a Linux
   raw-clone task panic test in
   `tests/unittests/runtime/task-runtime-integration.cc`
   (`task-runtime-integration`, registered with
   `ZOM_ENABLE_PRIVILEGED_LINUX_SANDBOX_TESTS=ON` on Linux x86-64/AArch64)
   that starts a raw-clone task triggering `!!`/`__zom_panic` and asserts
   whole-process exit `101`, the canonical single-line stderr record, and that
   `join` does not return or read the result slot.
5. Migrate every baseline consumer listed in Compatibility And Rollout in the
   same change: `tests/unittests/runtime/panic-test.cc`,
   `tests/unittests/runtime/alloc-test.cc`, `tests/tools/check-error-panic.py`,
   `tests/tools/check-native-run.py`, the fixture comment in
   `tests/integration/error-panic/src/main.zom`, and any
   `tests/unittests/runtime/runtime-c-abi.c` header/constant expectations.
   Replace all legacy `panic(kind=...)` and `SIGABRT` assertions with the target
   line and exit `101`.
6. Add runtime unit coverage for every discriminant `0..8`, null/out-of-range
   `kind`, null/empty file/message/payload, forced-unwrap/forced-cast detail
   and fallback, CR/LF single-line escaping, concurrent-panic single-writer
   discipline, and output-side expansion boundaries: a 4,096-byte residual of
   all CR, all CRLF, all LF, and multi-byte UTF-8 at scalar boundaries combined
   with a 1,024-byte all-CRLF/all-CR path must stay at or below 8,192 total
   bytes, respect component output caps, keep valid UTF-8, never split a
   CR/LF escape or multi-byte scalar, and end with exactly one newline.
7. Run the G3.1 verification gate on the final source tree (see Test Plan).

G3.2 -- `as!` `ForcedCast` lowering and end-to-end native verification:

1. Prerequisite (owner `binder-checker`, RFC 0005, status `IMPLEMENTING`):
   deliver checker production of `CastMode::ForcedChecked` for legal `as!`
   checked casts and validator admission of `ForcedChecked` at
   `compiler/checker/inference/checked-facts-validation.cc:510,1247` while
   rejecting illegal combinations fail-closed. This RFC does not modify RFC
   0005 rules or `compiler/checker/**`; G3.2 panic lowering starts only after
   that RFC 0005 slice lands.
2. HIR (`compiler/hir/build/recursive-hir-expressions.cc`) accepts
   `CheckedCastFact` with `CastMode::ForcedChecked`, preserving the verified
   source/target semantic types, canonical RFC 0005 type display, cast kind, and
   operator source span; it must continue to reject `OptionalChecked` and
   unsupported cast kinds without fabricating a forced panic or residual view.
3. Built MIR (`compiler/mir/built-mir.h`,
   `compiler/mir/build/recursive-mir-errors.cc`) lowers the recorded runtime
   cast check exactly once. The success edge yields the target type; the failure
   edge enters a distinct forced-cast panic terminator carrying the operator
   span and canonical `"<source-type> as! <target-type>"` message. It must not
   reuse the `!!` residual-payload path or `MirUnreachableKind::ForcedUnwrapPanic`.
4. LIR (`compiler/lir/lir-panic-lowering.cc`,
   `compiler/lir/lir-drop-lowerer.cc`,
   `compiler/lir/lir-function-lowerer-internal.h`) lowers that terminator by
   building `ZomPanicInfo` with `kind = 8`, the operator span, the canonical
   message, `payload = NULL`, `backtrace = NULL`, and `taskId = 0` (or verified
   identity), then emitting the existing noreturn `__zom_panic(ptr)` call and
   `Unreachable` continuation.
5. Keep LIR/LLVM verification aligned: the existing `void(ptr)` declaration
   check and LLVM `NoReturn` attribute cover the new call; add or extend
   `tests/unittests/compiler/lir/mir-to-lir-test.cc` (`mir-to-lir-test`),
   `tests/unittests/compiler/lir/lir-verifier-test.cc`
   (`lir-verifier-test`),
   `tests/unittests/compiler/backend/llvm-translation-test.cc`
   (`llvm-translation-test`), and
   `tests/unittests/compiler/artifact/publication/executable-inspector-test.cc`
   (`publication-executable-inspector-test`) for the forced-cast path.
6. Add an end-to-end native fixture under `tests/integration/` (registered in
   `tests/CMakeLists.txt`) that forces an `as!` cast failure, links against the
   runtime archive, and runs to process exit: assert exit code `101` and the
   exact stderr line
   `zom: panic: forced-cast: <file>:<line>:<column>: cast <source> as! <target>`.
   Add success-cast, non-forced `as?`, and unsupported-cast negative/positive
   coverage alongside the existing `error-panic` and `native-run-cli` lanes.
7. Update `tests/tools/check-error-panic.py` and
   `tests/tools/check-native-run.py` for the forced-cast expectation while
   preserving the G3.1 forced-unwrap expectation.
8. Run the G3.2 verification gate (LLVM preset, native tests, and the full
   gates) and update the design/spec docs listed in Documentation And Teaching
   Plan.

## Test Plan

- Configure and build (sanitizer default):
  `cmake --preset sanitizer` and `cmake --build --preset sanitizer`.
- Runtime unit tests:
  `ctest --preset default -L unittest -R '^(panic-test|alloc-test|process-test|runtime-c-abi)$' --output-on-failure`,
  covering `ZomPanicKind` `0..8` and out-of-range clamping, `ZomPanicInfo`
  field mapping, exact single-line format for all kind tokens, null `info` and
  null/empty fields, forced-unwrap/forced-cast details and
  `<panic payload unavailable>` fallbacks, CR/LF single-line escaping, exit
  code `101` with ignored/blocked `SIGABRT`, concurrent-panic single-writer
  discipline, and output-side expansion boundaries: a 4,096-byte residual of
  all CR, all CRLF, all LF, and multi-byte UTF-8 at scalar boundaries combined
  with a 1,024-byte all-CRLF/all-CR path must stay at or below 8,192 total
  bytes, respect component output caps, retain valid UTF-8, never split a
  CR/LF escape or UTF-8 scalar, and end with exactly one newline.
- Linux raw-clone panic isolation: in a Linux x86-64/AArch64 build configured
  with `ZOM_ENABLE_PRIVILEGED_LINUX_SANDBOX_TESTS=ON`, run
  `ctest --preset default -R '^task-runtime-integration$' --output-on-failure`.
  The new case in `tests/unittests/runtime/task-runtime-integration.cc` starts
  a raw-clone task that triggers `!!`/`__zom_panic`; in a forked child it
  asserts the whole process exits with status `101` (`WIFEXITED` and
  `WEXITSTATUS == 101`), stderr contains exactly one canonical
  `zom: panic: ...` line, and `join` does not return or read the result slot
  because `zomExitGroup(101)` terminates the whole thread group.
- Full unit suite: `ctest --preset default -L unittest --output-on-failure`.
  Existing LIR/LLVM declaration coverage includes `mir-to-lir-test`,
  `lir-verifier-test`, `llvm-translation-test`, and
  `publication-executable-inspector-test`; G3.2 extends them for forced cast.
  In the LLVM build the same targets run from `build-llvm` under
  `ctest --test-dir build-llvm -L llvm --output-on-failure`.
- Lit/conformance: `ctest --preset default -L lit --output-on-failure`,
  including the existing error-operator lit cases and the G3.2 forced-cast
  source cases once added.
- Abort/G4 cleanup boundary: a unit or native fixture with a live owned value
  whose declared `deinit` would emit a sentinel on normal exit must produce only
  the panic record and exit `101`; no `deinit` or RFC 0069 G4 logical drop
  action may execute on the abort edge, while the existing G4 normal-path drop
  tests remain green.
- LLVM and native end-to-end verification (G3.1/G3.2):
  `LLVM_DIR=<pinned LLVM 22.1.8 CMake package> cmake --preset llvm`,
  `cmake --build --preset llvm`, then
  `ctest --test-dir build-llvm -L llvm --output-on-failure`. Targeted runs:
  `ctest --test-dir build-llvm -R '^(error-panic|native-run-cli)$' --output-on-failure`.
  `error-panic` links the emitted object with the delivered runtime archive and
  `entry.o`, asserts the `__zom_panic` import/definition, runs the program, and
  asserts exit `101` and the exact stderr record. `native-run-cli`'s
  `--panic-case` exercises `zomc run` end to end and must observe exit `101`
  and the exact line, not `terminated by signal 6.`. G3.2 adds the forced-cast
  native fixture to the same lanes.
- Coverage and sanitizer evidence:
  `cmake --preset coverage` and `cmake --build --preset coverage`, then
  `ctest --preset coverageTests` (or `ctest --preset coverageCollectionTests`
  for profile collection) verifies the `ZOM_RUNTIME_HOST_COVERAGE_TEST` flush
  path and renderer branch coverage, including that a Linux raw-clone task
  skips the flush and never touches libc stdio/TLS. The default `sanitizer`
  preset covers ASan/UBSan unit and native runs.
- Generated files: no generated schema or codegen output changes. New or
  updated conformance/native expectation files for the target record and exit
  code are the only test-fixture additions.
- Repository gates (final bytes):
  `python3 scripts/check-rfc.py`, `python3 scripts/check-format.py`,
  `scripts/run-repo-lint.sh`, and `python3 scripts/check-english-only.py`.

## Open Questions

None

## Status History

| Date | Status | Notes |
|---|---|---|
| 2026-08-24 | DRAFT | Initial draft. |
| 2026-12-24 | REVIEW | Baseline alignment revision on `c42257e1`: distinguished the interim abort shim from the target contract; froze `ZomPanicKind` `0..7` plus `ZOM_PANIC_FORCED_CAST = 8`, the C11 `ZomPanicInfo`/`PanicInfoView` mapping and fallbacks, the single-line bounded stderr record with process-wide atomic spin lock, exit code `101` via `_Exit`/`_exit`, RFC 0060 raw-task and RFC 0069 G4/G3 boundaries; aligned Repository Impact paths and owners; split G3.1/G3.2 implementation and test plans against the real CMake presets/CTest lanes; resolved Open Questions to `None`; added the review tracker. |
| 2026-12-24 | REVIEW | Round 2 revision addressing Round 1 independent review findings M46-1, M46-2, M46-3, m46-1, and m46-2; pending independent Round 2 owner review. |
| 2026-12-24 | REVIEW | Round 3 revision addressing Round 2 independent review finding m46-3 (aligning kForcedCastPanicKind = 8 slice attribution to G3.1 addition and G3.2 consumption); pending independent Round 3 owner review. |
| 2026-12-24 | ACCEPTED | Round 3 independent read-only final review of frozen commit `43c3b40177183063847d78b5174f14f64cabc7f7` returned APPROVE from all seven required owners (`rfc`, `error-system`, `ir-backend`, `runtime-memory`, `concurrency`, `spec-audit`, `verification`), closing `m46-3` with 0 BLOCKER / 0 MAJOR / 0 MINOR and no new findings. Accepted by owner decision on 2026-12-24; `approvers` lists all seven required owners and `decision` points to the Decision Record in the review tracker. This acceptance advances only the document status to `ACCEPTED` with `implementation: TBD`; G3.1 and G3.2 implementation remain planned. Every normative clause from `## Summary` through `## Open Questions` remains byte-identical to `43c3b40177183063847d78b5174f14f64cabc7f7`. |
