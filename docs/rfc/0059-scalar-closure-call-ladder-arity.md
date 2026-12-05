---
rfc: 59
title: Scalar Closure And Call Ladder Arity Beyond Two
type: compiler
status: IMPLEMENTING
author: ZOM Compiler Team
review-manager: rfc
required-owners: [ir-backend, verification, rfc]
approvers: [ir-backend, verification, rfc]
created: 2026-11-11
updated: 2026-11-14
area: compiler
requires: [10, 21, 57]
supersedes: []
superseded-by: []
discussion: docs/rfc/tracking/0059-scalar-closure-call-ladder-arity-review.md#discussion-record
decision: docs/rfc/tracking/0059-scalar-closure-call-ladder-arity-review.md#decision-record
implementation: docs/rfc/tracking/0059-scalar-closure-call-ladder-arity-review.md#implementation-tracker
tracking-issue: docs/rfc/tracking/0059-scalar-closure-call-ladder-arity-review.md#implementation-tracker
---

# RFC 0059: Scalar Closure And Call Ladder Arity Beyond Two

## Summary

Admit scalar non-capturing closures with three declared parameters on the
Linux x86-64 native path. HIR verifies its source arity limit. MIR and LIR
represent call operands as vectors. Module lowering translates each argument
and the structural verifier checks the call's carriers and successors.

## Motivation

The closure narrowing track (RFC 0057 and the non-capturing parts of RFC 0058)
has exhausted every HIR-only count and parameter-key slice. The simple closure
arms now cover one or two parameters, an identifier naming either declared
parameter, and repeated operands, across bare references, arithmetic,
parameter-plus-literal, and unary bodies in both expression-body and
block-body spellings. The next shape users ask for is a closure that takes
three or more scalar parameters, for example:

```zom
fn entry() -> i32 {
  let f = (a: i32, b: i32, c: i32) -> i32 => a + b + c;
  let g = f;
  return g(1, 2, 3);
}
```

The bound applies consistently to closure bodies and closure-value calls.
The fixture exercises that contract on the native path.

## Goals

- Define an explicit scalar closure source bound within the LIR call capacity.
- Let a non-capturing scalar closure with up to the new bound of declared
  parameters lower through HIR, Built MIR, LIR, LLVM, object emission, linking,
  and `zomc run` on Linux x86-64, in both expression-body lambda and block-body
  function-expression spellings.
- Verify argument and carrier correspondence for every admitted width.
- Keep every over-bound shape, receiver/raising/ABI-declared closure, and all
  capturing-closure behavior on their existing fail-closed paths.

## Non-Goals

- No change to capture representation, the environment parameter, or the
  RFC 0058 capture boundary. This RFC is strictly about non-capturing scalar
  closure and call arity.
- No new value carrier: only the admitted integer scalar carriers are in scope.
  Boolean-carrier, float-ABI, aggregate-by-value, and reference/move parameter
  widening stay on their own tracks.
- No varargs, no function-typed parameters, and no generic-closure dispatch.
- No change to the platform calling convention, the runtime entry object, or
  any target other than Linux x86-64.
- No unbounded arity. The bound stays an explicit compile-time constant chosen
  inside the register-resident scalar range, not an open-ended vector.

## Prior Art

The codebase already proves that the lower layers are arity-agnostic once a
value crosses the cap.

- `MirCodePointerCallTerminator` (`compiler/mir/built-mir.h:652`) stores
  `zc::Vector<MirOperand> arguments`; the MIR representation has no fixed arity.
- The LIR algebra codec encodes sequences with `EncodeFramedSequence`, a
  big-endian element count followed by elements
  (`compiler/lir/lir-algebra-codec.h:98`). Argument count is part of the framed
  payload rather than a fixed-width schema field, so admitting more elements
  does not change a tag or the encoding of any existing module.
- The LLVM translator builds the indirect-call function type and argument list
  by looping over the terminator carriers and arguments
  (`compiler/backend/llvm/llvm-translator.cc:768-780`). It derives the LLVM
  function type from the carriers rather than a hard-coded prototype.
- The SysV x86-64 calling convention passes the first six integer arguments in
  registers. A modest scalar bound stays register-resident, and the bundled
  `runtime/entry-linux-x86_64.S` bootstrap imposes no argument-count assumption
  because closures lower to ordinary platform functions.

The precedent for a coordinated cap raise already exists in the multi-argument
direct-call work described in `docs/design/ir/lowerable-constructs.md`, which
lifted an earlier single-argument ceiling for same-module direct calls through
the same module-level lowering.

## Guide-Level Explanation

For a user, the change makes the number of scalar parameters a closure can
take match the number of scalar arguments a call can carry, up to one documented
limit instead of two. Programs that currently fail to compile with a capability
diagnostic begin to compile and run when they stay within that limit; programs
over the limit, or programs that still rely on an unsupported carrier, keep the
same single diagnostic and never produce an internal compiler error.

For a compiler contributor, the limit is enforced in two places that must move
together: an HIR admission constant that decides whether a closure body is
lowered at all, and an LIR terminator constant that decides whether a call can
even be represented. The representations between and below them already hold
variable-length argument vectors, so the implementation is a bound change plus
validator generalization rather than a new data path.

```mermaid
flowchart TD
    H["HIR scalar closure admission"] --> M["Built MIR code-pointer call"]
    M --> L["Module lowering and typed LIR call"]
    L --> V["LIR structural verifier"]
    V --> B["LLVM native backend"]
```

## Reference-Level Design

### Enforced boundaries

HIR declares separate bounds for scalar closure parameters and closure-value
call arguments. The compiler verifies that admitted calls fit the LIR
representation. Built MIR retains the call target, typed argument vector,
destination place, and continuation edge. `MirToLirLowering::lowerModule`
lowers those fields per call. The LIR factories enforce
`kMaxCallArguments`, and the structural verifier checks the argument
carriers and destination independently. The source-level arity policy is
owned by HIR. The LIR limit controls the encoded native call vector.

## Repository Impact

| Area | Paths | Owner |
|---|---|---|
| LIR call representation and lowering | `compiler/lir/lir-module.h` (`kMaxCallArguments`), `compiler/lir/lir-module.cc` terminator factories, `compiler/lir/mir-to-lir.{h,cc}` argument lowering | `ir-backend` |
| HIR admission mirror | `compiler/hir/build/hir-builder.cc` and `compiler/hir/hir-module.cc` closure parameter and call-argument constants and predicates | `ir-backend` |
| Independent validation | `compiler/lir/verify/` structural verifier carrier and edge checks | `verification` |
| Conformance and native gates | new three-parameter closure corpus fixtures with AST/grammar/diagnostics expectations, native integration packages, session and LIR ztests, corpus parity snapshots | `verification` |
| RFC process | this RFC and the RFC 0057/0058 tracker relationship | `rfc` |

## Security And Safety Impact

No new trust boundary or unsafe construct is introduced. All admitted
parameters remain by-value Copy scalars passed through the existing typed LIR
carriers and the platform calling convention. The independent LIR verifier
continues to validate every emitted call; widening a matcher without
strengthening the per-argument correspondence would be rejected in review and
caught by the validator and the native gates. The explicit constant keeps
register-resident scalar arity bounded, so stack-argument lowering and its
additional safety analysis are deliberately deferred rather than accidentally
enabled. Over-bound and unsupported-carrier programs keep failing closed with
the existing capability diagnostic.

## Drawbacks And Risks

- Validator generalization is the highest-risk step. A matcher rewritten to a
  loop could silently weaken a count or carrier check. Mitigation: keep the
  exact existing assertions for widths zero through two, add the wider-width
  assertions alongside them, and require the old LIR oracle suites to pass
  unchanged.
- Two constants in two areas must stay equal. A drift where HIR admits a width
  the LIR cap rejects would recreate a fail-closed seam. Mitigation: a
  cross-layer ztest that asserts the HIR closure bound does not exceed the LIR
  call bound, and comments at both constants referencing each other.
- Register pressure grows with width. Staying within the SysV integer register
  set avoids stack-argument codegen; choosing a bound beyond it would require
  work this RFC explicitly excludes.
- The same `kMaxCallArguments` also bounds direct calls and aggregate field
  flattening. Raising it widens those surfaces too, so their existing tests
  must be re-run even though their behavior at widths up to two is unchanged.

## Alternatives Considered

- Keep the cap at two and special-case a third closure parameter with a new
  dedicated LIR terminator. Rejected: it adds an operation and codec tag to
  describe something the vector representation already encodes, multiplying
  the validator and translator surface for one extra slot.
- Remove the cap entirely. Rejected: it would admit stack-argument lowering and
  unbounded prototypes without the corresponding ABI and safety analysis, and
  it breaks the explicit fail-closed design of the terminator factories.
- Widen HIR first and handle the LIR rejection later. Rejected as explained in
  the design section: it cannot produce a runnable program and risks turning a
  clean capability drain into a lower-layer invariant failure.

## Compatibility And Rollout

Source compatibility is preserved: no existing admitted program changes
meaning, and previously rejecting programs either start compiling when within
the new bound or keep the identical diagnostic above it. The rollout is staged
so each layer is verifiable before the next opens. Rollback is a single
revert of the coordinated constant and predicate change set; because no codec
tag, carrier, or ABI surface changes, reverting restores the exact prior
rejection behavior with no data migration or artifact invalidation.

## Documentation And Teaching Plan

- Update `docs/design/ir/lir.md` and `docs/design/ir/lowerable-constructs.md`
  to state the new scalar call/closure width and mark the three-parameter
  closure as an admitted end-to-end construct with its native package.
- Record the milestone on the RFC 0057 closure tracker and note on the RFC 0058
  tracker that the LIR call capacity also constrains capture width.
- Keep the spec grammar unchanged because parameter count is a lowering
  capability, not a grammar rule; grammar expectations continue to mark wider
  sources as parsing legally while semantic admission decides the rest.

## Operational Readiness

- The full sanitizer preset (`ASan` plus `UBSan` plus LeakSanitizer) must stay
  green, including the LIR structural verifier and LLVM translation suites.
- `run-repo-lint.sh`, the format gate, and the English-only content gate must
  pass with no generated-file drift.
- Both corpus parity channels must show only added or newly admitted keys and
  zero changes to retained keys, evidencing the bitwise-stability claim.
- Native execution evidence is required through `native-run-cli` and
  `object-emission-cli` on Linux x86-64; cross-target rejection remains
  unchanged.

## Acceptance Criteria

- A non-capturing three-parameter scalar closure in both expression-body and
  block-body spellings compiles, links, and returns the correct native exit
  code through a whole-local copy chain, with zero diagnostics and zero
  incidents.
- A closure over the new bound, a receiver/raising/ABI-declared closure, and a
  capturing closure outside the existing flags each retain one clean `ZOM4099`
  with no internal compiler error.
- The HIR closure bound is provably no wider than the LIR call bound, and every
  admitted call up to that bound passes the independent LIR verifier.
- Existing zero-, one-, and two-argument LIR modules, object bytes, and parity
  hashes are unchanged.
- `python3 scripts/check-rfc.py` and the complete sanitizer and repo-lint gates
  pass.

## Implementation Plan

1. Land failing RED tests and native fixtures for the three-parameter closure
   and an over-bound rejection, with no production change.
2. Lower typed argument vectors and verify the declared carrier contract
   for each admitted call.
3. Add a cross-layer bound-equality ztest, then raise the two HIR closure
   constants in lockstep and admit the wider non-capturing scalar closure.
4. Add the conformance four-way fixtures, native packages, ztests, and parity
   snapshots, then run the full gate set and update the design notes.

## Test Plan

- LIR ztests covering argument widths zero through the new bound and an
  over-cap factory rejection, asserting the terminator factory refuses the
  over-cap vector.
- Structural-verifier ztests for argument count, carrier, and edge
  correspondence at admitted widths.
- Compiler-session ztests asserting the three-parameter closure publishes the
  expected parameter count, one parameter reference per use, and a matching
  argument count, with HIR and MIR function inventory counts pinned.
- Native integration packages registered on `native-run-cli` and
  `object-emission-cli` asserting the linked executable exit code, plus a
  four-way conformance negative locking the over-bound drain.
- Full `ctest --preset default`, `run-repo-lint.sh`, format, English-only, and
  both corpus parity channels.

## Open Questions

None

## Status History

| Date | Status | Note |
|---|---|---|
| 2026-11-11 | DRAFT | Initial design proposal for coordinated scalar closure and call-ladder arity beyond two; no production code changed. |
| 2026-11-11 | REVIEW | Entered independent technical gate review. |
| 2026-11-11 | ACCEPTED | Technical gate approved; bound increment limited to three, aggregate flattening keeps the shared cap, float carrier width deferred. Local implementation authorized, no push or merge. |
| 2026-11-11 | IMPLEMENTING | Milestone 1 landed locally: the three-parameter bare parameter-reference closure lowers and runs natively; arithmetic, parameter-plus-literal, and unary three-parameter body arms remain on the ZOM4099 drain. See the implementation tracker for the root-cause correction and parity evidence. |
| 2026-11-12 | IMPLEMENTING | Milestone 2 landed locally: the three-parameter flat unary, parameter-plus-literal, and two-identifier arithmetic body arms now lower and run natively, while four-parameter arms and the nested three-leaf `a + b + c` body keep the ZOM4099 drain. HIR predicate-only change; all retained parity keys byte-identical. |
| 2026-11-13 | IMPLEMENTING | Milestone 3 landed locally: the one-level nested three-parameter arithmetic body (`a + b + c`, mirrored orientation, repeated operands, subtraction order) lowers and runs natively in the expression-body lambda spelling; four-parameter, depth-two, and both block spellings keep the ZOM4099 drain. HIR-only eight-node stride change; all retained parity keys byte-identical. |
| 2026-11-13 | IMPLEMENTING | D160 landed locally: the one-level nested three-parameter arithmetic body now lowers and runs natively in both block spellings (block-body function expression and block-body paren-arrow lambda), including orientation, repeated operands, subtraction order, and the two-parameter literal-outer block arm. A closure-local single-return block probe reaches the existing XOR-binary gate without changing the shared `functionReturnShape` classifier, so module, method, and destructor admission is unchanged. Four-parameter, depth-two, and flat block-lambda boundaries keep the ZOM4099 drain; all retained parity keys byte-identical. |
| 2026-11-13 | IMPLEMENTING | D176 landed locally: the two-statement sequential-local block family (one let binding over two parameters plus a trailing return binary over that local and a literal or the third parameter) lowers and runs natively at three-parameter arity in both block spellings, including subtraction and the reversed trailing orientation. A closure-local two-statement block probe widens the parameter-count gate from two to two-or-three without changing the shared `functionReturnShape` classifier, so module, method, and destructor admission is unchanged. The binding requires canonical first-left, second-right operand order; a reversed binding keeps the clean ZOM4099 drain instead of the internal incident rail. Three-statement, local-local, and non-identifier binding boundaries keep the ZOM4099 drain with zero incidents; all 1164 retained parity keys are byte-identical across both channels. |
| 2026-11-14 | IMPLEMENTING | D191 landed locally: the closure-local sequential block rail generalizes from one leading let binding to a sequence of N primitive-binary let bindings whose operands resolve lexically to earlier locals or declared parameters, followed by a binary return, in both block spellings at two- and three-parameter arity. Three- and four-statement chains run natively (exit 61 and 71). A closure-local probe and a measured 2 + 4*N verifier stride reuse the existing N-binding emitter and MIR lowering unchanged, so the shared functionReturnShape classifier, MIR, LIR, codec, LLVM, and runtime are untouched; module, method, and destructor admission is unchanged. The D176 canonical parameter-slot gate is replaced by lexical resolution, so reversed operand order lowers as it already does for module functions. Outer-local, forward, self-reference, non-binary-binding, and non-let boundaries keep the ZOM4099 drain with zero incidents; all retained parity keys are byte-identical across both channels. |
