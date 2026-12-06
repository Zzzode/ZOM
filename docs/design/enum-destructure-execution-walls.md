# Enum Destructure Execution Walls

Status: measured wall map, 2026-11-26, branch `rfc0060-task-runtime`. This historical
engineering report records the compiler measurements at that revision. For the
current emission checks see [LIR](ir/lir.md).

Scope: taking a `match` over an enum parameter with three or more qualified
tuple-variant pattern arms from verified HIR to a native exit code.

## 1. Baseline

| Probe | Shape | Result |
|---|---|---|
| three-arm destructure fixture | one `fn pick(t: Tri)` with three payload arms | `--check` exit 0; `--emit=binary` exit 1, "MIR to LIR lowering rejected" and no object |
| two-arm destructure fixture | one `fn entry(r: Result)` plus `fn fetch()` | `--emit=binary` exit 0 with `zom.conditional_cmp` in the object |
| `let t: Tri = Tri::B(42); return pick(t);` | by-value aggregate call with an enum-construction initializer | `--check` exit 1, ZOM4099 at the call |
| `return pick(Tri::B(42));` | construction as a direct call argument | `--check` exit 1, ZOM4099 at the call |
| `let r: Pair = ...; match r { ... }` | local-expression scrutinee | `--check` exit 1, ZOM4099 on the enclosing function |
| `match` over a local, any admitted pattern family | bool, integer, unit enum, destructure | `--check` exit 1, ZOM4099 |

Reproduce with
`python3 tests/tools/run-zomc-package.py --zomc build-sanitizer/bin/zomc compile --check <source>`.

## 2. Wall 1: the ladder routes by function count, not by shape family

At the measured revision, the CLI selected the backend slice by module
function count. A one-function module entered `lowerStandaloneFunction`,
which tried every single-function template in order. The two-function branch
also tried the call-module carriers. The current emission entry point is
`tools/zomc/zomc-native.cc`.

The three-arm fixture declares only `pick`, so it is routed to the standalone
ladder. The chained-conditional call carrier
(`MirToLirLowering::lowerCallModuleWithChainedConditionalCallee`) is reachable
only from the two-function branch and is never consulted for this fixture. No
standalone template admits a `2N+2`-block chain: every standalone conditional
template gates on a four-block diamond, and `lowerGeneralScalarFunction` maps
only integer and bool slots, so an enum-typed parameter is declined.

The two-arm case works because `lowerEqualityConditionalReturn` is a standalone
four-block template that already implements the payload arm: it declares the
scrutinee parameter with `enumAggregateCarrierFor` (tag `i32` at field 0,
payload at field 1), extracts the tag into a synthesized temporary, compares it
with the discriminant, and lowers an arm whose MIR rvalue is `ExtractField` to
`Statement::extractField`.

## 3. Wall 2: the translation validator enumerates shapes

`LirStructuralVerifier` accepts a well-formed module, but the emission path also
runs `TranslationValidator`, which proves the LIR preserves the presented MIR.
It rejects any divergence between the MIR local set and the LIR slot set, and
between MIR statements and LIR statements, unless the shape is one it
recognises and accounts for explicitly.

The only enum-destructure shape it recognises is
`EnumDestructureConditional`: exactly three MIR locals (parameter, result, bool
temporary) and exactly four blocks. The synthesized tag temporary is admitted
because that shape names it. Every other shape with a synthesized LIR slot has a
parallel branch: receiver field read, raw dereference, receiver field arithmetic,
error unwrap, and the void-then-value call.

A `2N+2`-block chain with `N` condition temporaries and `N` synthesized tag
temporaries matches none of them, so a lowering that emits it is rejected with
`TranslationFaultKind::SlotSetMismatch` and surfaces as an internal incident,
not as the clean "no backend slice" rejection. Measured on an experimental
carrier: incident `db178b9c`, `Ir / LirVerification / InvalidFact`.

Consequence: adding a chained conditional carrier requires a matching
`TranslationValidator` shape branch. Reusing the four-block branch by shape is
not possible; the block and slot counts differ.

## 4. Wall 3: only a zero-parameter caller becomes the entry

`moduleEntrySymbol` emits `zom.module_init` only for a zero-parameter function,
and the runtime entry point calls it with no arguments. `zomc run` rejects a
module without that symbol.

A destructuring function necessarily takes the scrutinee as a parameter, so it
is never the entry. A native run case therefore needs a second, zero-parameter
function that constructs a payload-carrying value and calls the destructuring
function. The only runnable aggregate-call carrier,
`lowerByValueAggregateCallModule`, requires the caller's sole local to be
initialised by a `StructLiteralExpr`; the HIR shape classifier routes every
`CallExpression` initializer to the existential-call slice, so an enum
construction never reaches it.

## 5. Evidence gaps found while measuring

These are defects in existing coverage, not in the carriers.

1. `zomc run` on the two-arm destructure fixture exits 0 without executing the
   destructure: `zom.module_init` is `fetch()` and `zom.conditional_cmp` is never
   called. Symbol presence in the object is not a call edge. The fixture is
   registered as object emission only, so nothing asserts the destructure runs.
2. No fixture in the tree runs a tuple-variant destructure through a native exit
   code. The three-arm fixture is registered as a reject case, which pins only
   that emission fails closed.
3. A `match` over a local scrutinee is rejected for every admitted pattern
   family, so the spec statement that the scrutinee may be a local resolved
   downstream was wrong; Ch.05 now states the measured rule (a parameter).

## 6. Slices

Each slice flips a named probe. "Implemented a layer" is not acceptance.

| Slice | Change | Probe flip | State |
|---|---|---|---|
| S1 | HIR builder, HIR verifier, and MIR builder accept a payload arm in the chained carrier | three-arm fixture: internal incident `2cbceb08` to `--check` exit 0 | landed |
| S2 | standalone `2N+2` chained destructure carrier in the single-function ladder | three-arm fixture `--emit=binary`: exit 1 to exit 0 with an object | blocked on Wall 2 |
| S3 | `TranslationValidator` chained-destructure shape branch | the same probe stops surfacing `SlotSetMismatch` | blocked by S2 |
| S4 | HIR admission of an enum-construction initializer for the by-value aggregate call | `let t: Tri = Tri::B(42); return pick(t);`: ZOM4099 to exit 0 | not started |
| S5 | by-value aggregate call carrier accepts a chained destructure callee | a two-function fixture reaches `zomc run` with exit 42 | not started |

S2 and S3 are one change: a carrier that the validator does not recognise does
not reach object emission, and landing the carrier alone converts a clean
capability rejection into an internal incident.

The experimental S2 patch is preserved at
`/tmp/p0-gate/p02-chained-carrier.patch` (274 lines, sha256
`fc49297487b7e446409ad5adda1046ea9be9dbe5e215729292fa03c791a6d230`) and was
reverted from the tree because it produced the incident above without the S3
branch.

## 7. Rejected alternatives

1. **Widen `lowerCallModuleWithChainedConditionalCallee` instead.** Excluded:
   the fixture is a one-function module and never reaches that carrier; and the
   carrier's caller argument gate is constant-only, so a payload-carrying enum
   argument cannot be built in any admitted source shape today.
2. **Widen the direct-call argument carrier to accept `pick(Tri::B(42))`.**
   Excluded: the checker admits only five argument forms and the HIR argument
   loop admits four, so a checker-only widening degrades a clean ZOM4099 into an
   internal incident; and the naive widening admits multi-argument calls
   silently, because the checked call envelope does not compare the argument
   count against the callee parameter count.
3. **Emit no tag temporary in LIR.** Excluded: the comparison needs an integer
   tag operand, the MIR condition temporary carries one bit, and no aggregate
   constant exists in MIR or LIR, so the tag must be extracted into a slot that
   has no MIR local.
4. **Give the MIR builder a tag local so the slot sets match.** Excluded: it
   changes the verified MIR shape, its verifier, and every record checksum for a
   producer-side convenience, and it would diverge from the four-block carrier
   that solves the same problem with a synthesized LIR slot.
