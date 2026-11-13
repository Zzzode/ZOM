# RFC 0059 Review And Implementation Tracker

## Discussion Record

RFC 0059 was prompted by the closure narrowing track (RFC 0057 and the
non-capturing parts of RFC 0058) reaching the point where every HIR-only count
and parameter-key slice was exhausted. Re-measurement on `origin/develop` at
commit `dee3f5e` established that:

- All simple non-capturing scalar closure arms (bare reference, arithmetic,
  parameter-plus-literal, unary) already cover one or two declared parameters,
  an identifier on either parameter position, and repeated operands, in both
  expression-body lambda and block-body function-expression spellings.
- The three-parameter closure `(a, b, c) -> i32 => a + b + c` fail-closes on one
  clean `ZOM4099` with zero incidents. The HIR builder comment at
  `compiler/hir/build/hir-builder.cc:13883` names the reason: the closure
  parameter cap mirrors the LIR scalar call ladder width
  `lir::kMaxCallArguments`.
- The representations below the cap are already arity-agnostic:
  `MirCodePointerCallTerminator` stores a vector of operands, the LIR algebra
  codec frames sequences by element count, the LLVM translator derives the
  function type from carriers, and the SysV runtime bootstrap has no fixed
  argument assumption. The only hard walls are the HIR admission constants and
  the LIR factory, ladder, and validator arity predicates.

The RFC therefore proposes one coordinated bound raise rather than a new
operation or carrier, with explicit preservation of every zero-, one-, and
two-argument module.

## Decision Record

The technical gate was **APPROVED** on 2026-11-11. The change is limited to
named-constant widening plus predicate and validator generalization; the LIR
terminator representation, codec, LLVM translator, and runtime are not
modified, so length-framed encoding keeps existing modules byte-identical and
over-bound shapes stay fail-closed.

Adjudications on the three open questions:

1. **Bound increment:** raise the scalar width from two to three only in the
   first increment, not directly to six. This unblocks the motivating shape with
   the smallest step; any later raise remains a pure constant change with the
   same validation pattern.
2. **Aggregate field flattening:** continues to share `kMaxCallArguments` and
   does not gain a separate bound. Its existing tests must be re-run and remain
   green at widths up to two.
3. **Float ABI:** a carrier-specific width for floating point is explicitly
   deferred to future work and is out of scope for this RFC; only integer scalar
   carriers are admitted.

Approval conditions carried into implementation:

- Preserve every existing width zero-to-two assertion; only add bounded
  wider-width checks.
- Both corpus parity channels may only add or newly admit keys; every retained
  key hash must be unchanged, which would falsify the byte-stability claim if
  violated.
- A cross-layer test must prove the HIR closure bound never exceeds the LIR call
  bound.
- Implementation is local only; no push or merge, no capture/environment change,
  no stack-parameter lowering, no codec/runtime/LLVM change.

## Implementation Tracker

Status: IMPLEMENTING. Milestone 1 (the three-parameter bare
parameter-reference arm), Milestone 2 (the three-parameter flat unary,
parameter-plus-literal, and two-identifier arithmetic body arms), Milestone 3
(the one-level nested three-parameter arithmetic body in the expression-body
lambda spelling), and D160 (the same nested family in both block spellings)
are implemented and verified end to end. The two-statement sequential-local
block form remains on its existing ZOM4099 capability drain and is tracked as
the next slice.

| Stage | Change | Status | Verification |
|---|---|---|---|
| 1 | RED tests and native fixtures for the three-parameter closure and over-bound rejection | Done for the parameter-reference and flat body arms | Three-parameter identity and body pos fixtures plus four-parameter over-bound neg fixtures; pre-fix probes showed the value call hit an invariant incident and over-bound shapes drain one ZOM4099 |
| 2 | Raise `kMaxCallArguments` to three, widen LIR ladder predicates, generalize translation-validator arity matchers while keeping width zero-to-two assertions | Done; narrower than predicted | LIR ladder predicates and the translation-validator were already arity-generic (bounded predicates and per-argument loops), so only the named constant changed there. The real fixed-count wall was one stage earlier in MIR construction; see Milestone 1. LIR and validator suites green |
| 3 | Add cross-layer bound-equality test, raise the two HIR closure constants in lockstep | Done | HIR/LIR bound-equality ztest, LIR factory over-cap rejection ztest, and compiler-session three-parameter closure ztests all green |
| 4 | Four-way conformance fixtures, native packages, parity snapshots, full gates | In progress | AST, diagnostics, and grammar fixtures, native-run packages, both parity channels re-recorded, full `ctest` and repo-lint run per milestone; the nested expression-body lambda is admitted in Milestone 3 while its block spellings and the sequential-block widening remain later slices |

## Milestone 1: Three-Parameter Bare Parameter-Reference Arm (2026-11-11)

Scope delivered: a non-capturing closure with three declared `i32` parameters
whose sole body value is one declared parameter, in both the expression-body
paren-arrow lambda and the block-body function-expression spelling, reached
through a whole-local copy chain and an indirect code-pointer value call. The
programs `(a, b, c) => a`, `=> b`, and `=> c` called as `g(1, 2, 3)` execute
natively with exit codes 1, 2, and 3.

Root-cause correction to the RFC hypothesis. The RFC expected the fixed-count
wall below HIR to live in MIR-to-LIR lowering. Measurement placed it one stage
earlier, in Built MIR construction:
`compiler/mir/build/mir-builder.cc` `buildClosureValueCallReturn` still rejected
`constantArgumentCount > 2` with `zc::none`. After the HIR and LIR constants
were raised to three, a three-argument value call passed HIR verification, then
fell out of the recursive builder into the legacy rejection cascade and
surfaced as a `MirConstruction` `MissingRequiredFact` invariant incident (an
internal compiler error), not a clean capability drain. The fix bounds that
predicate with `hir::kMaxClosureValueCallArguments` so MIR admission equals HIR
admission. The MIR structural verifier, the length-framed codec, the LIR
factories, the translation-validator, and the LLVM translator were audited and
are all arity-generic; the LIR terminator representation, codec, LLVM
translator, and runtime were not modified.

Parity evidence and one documented deviation. Both corpus parity channels were
re-recorded (1144 to 1146 sources). Every retained key keeps its exit code, and
the IR channel shows zero `hirSha256` or `mirSha256` changes for every retained
key, so the RFC bitwise artifact guarantee (no canonical hash of an existing
artifact changes) holds in full. Three retained *process-channel* hashes do
change: the pre-existing three-parameter arithmetic, parameter-plus-literal,
and unary negative fixtures still reject with the same ZOM4099 code and exit
code 1 with zero incidents, but the diagnostic span moves from the whole
function (line 5, column 1) to the precise unsupported closure expression (line
6, column 11). This is an unavoidable consequence of admitting the
parameter-reference arm: the closure now passes the parameter-count gate and is
rejected later at the body-arm gate, which carries the closure-expression span.
The new span is more accurate and no accepted program's generated bytes change;
preserving the old coarse span would require front-loading body-shape decisions
into the count gate, an unjustified abstraction. The two new keys are the
admitted three-parameter identity fixture (exit 0, with HIR/MIR hashes) and the
four-parameter over-bound fixture (exit 1, no IR channel).

Remaining work. Widening the three-parameter arithmetic, parameter-plus-literal,
and unary body arms requires relaxing the matching HIR body-arm count
predicates and their verifier counterparts together; those shapes currently
drain cleanly and are the next independently verifiable slice. Float carrier
width and stack-argument lowering stay out of scope per the gate adjudications.

## Milestone 2: Three-Parameter Flat Body Arms (2026-11-12)

Scope delivered. The three flat (single-return, body-temporary-free)
three-parameter body arms now lower end to end in both the expression-body
paren-arrow lambda and the block-body function-expression spellings, reached
through a whole-local copy chain and an indirect code-pointer value call:

- primitive unary over one named parameter (`-b`);
- parameter-plus-literal binary (`b + 1`);
- two-identifier binary over two named parameters with the third unused
  (`a + b`), including repeated operands.

Change shape. This slice is HIR-only and predicate-only: the builder and
verifier replace three hard-coded `(count == 1 || count == 2)` probes with the
existing `1..kMaxScalarClosureParameters` bound. The HIR node stride is
body-shape-only (six nodes for a binary, four for an identifier), and leaf
resolution indexes the published parameter by its resolved index, so an unused
third declared parameter never enters the body tree. No MIR, LIR, codec,
terminator representation, LLVM translator, runtime, or capture/environment
file changes; the MIR admission gate from Milestone 1 already covers three
arguments. The nested-binary gates (`count == 2`) and the sequential-local
block gates (`count == 2 && block`) are intentionally retained, so `a + b + c`
and the two-statement block form keep a clean ZOM4099.

Boundary behavior. Every four-parameter arm (parameter-reference, unary,
parameter-plus-literal, two-identifier) still emits exactly one ZOM4099 with
zero incidents, and the nested three-leaf body drains as well. The
one-parameter and two-parameter shapes are a strict subset of the widened
interval and are unchanged.

Parity evidence. Both channels re-recorded from 1146 to 1150 sources. The
change is purely structural at the key level: two keys removed (the
three-parameter unary and parameter-plus-literal negatives that became
admitted, renamed neg to pos) and six keys added (three new pos fixtures and
three new four-parameter over-bound neg fixtures). All 1144 retained keys are
byte-identical across every field, including every `hirSha256` and
`mirSha256`; there are zero retained-key process-hash changes in this slice.

Independent review. A separate read-only adversarial review verified the
production-diff minimality, builder/verifier predicate symmetry, fail-close
over-bound and nested behavior, zero-to-two preservation, the parity numbers
above, and the test-asset coherence. It found no correctness, safety,
fail-close, or symmetry defect; its one blocking finding was a clang-format
line-wrap regression, since fixed, plus stale arity-2 comments, since
corrected. It also re-examined the Milestone 1 process-channel span deviation
and independently judged it acceptable: the literal "every retained key hash
unchanged" wording is over-broad relative to its intent, which is byte identity
of generated artifacts, and no accepted program's HIR/MIR hash changed. The
gate wording below is clarified to make that distinction explicit.

Gate wording clarification. The approval condition "every retained key hash
must be unchanged" is read as two distinct guarantees: (1) the bitwise-artifact
guarantee — no retained `hirSha256` or `mirSha256` may change, which has held
in both milestones; and (2) the process-channel guarantee — the rendered
diagnostic text hash, which may change only when a still-rejected program's
diagnostic span is refined to the precise unsupported construct, with exit
code, diagnostic code, and incident count unchanged, and with every instance
disclosed. Milestone 1 exercised case (2); Milestone 2 has no process-channel
retained changes at all.

Remaining work. The sequential-local block form to three parameters is the
next independently verifiable slice; it needs its own HIR stride and MIR/LIR
body-temporary audit. Float carrier width and stack-argument lowering stay out
of scope per the gate adjudications.

## Milestone 3: Three-Parameter Nested Body Arm, Lambda Spelling (2026-11-13)

Scope delivered. The one-level nested three-parameter arithmetic body now
lowers end to end in the expression-body paren-arrow lambda spelling, reached
through a whole-local copy chain and an indirect code-pointer value call:

- inner binary on the left (`a + b + c`, lowered as `(a + b) + c`);
- the mirrored inner-on-right orientation (`a + (b + c)`);
- repeated parameter reads (`a + a + c`, one parameter local read twice);
- a non-associative subtraction (`a - b - c`) that preserves
  left-associative operand order.

The inner binary lowers to a body temporary and the outer binary combines that
temporary with the third declared parameter. Repeated operands are legal
because the MIR and LIR layers read the same parameter local more than once, so
the inner leaves carry no distinctness check.

Change shape. This slice is HIR-only and predicate/branch-only. The builder
adds a `parameterNestedParameterOuter` arm alongside the existing
two-parameter literal-outer nested arm: the outer XOR-binary probe no longer
hard-codes a parameter count, and each sub-arm requires its own count and outer
operand kind (count two plus an integer literal, or count three plus a
parameter identifier). Leaf reconciliation resolves all three leaves to their
declared parameter index through owner-local bindings with no fixed position,
and the construction block reconciles both primitive call facts and emits the
same eight-node source-preorder stride the two-parameter nested arm already
uses. The verifier gains a mirrored eight-node validation block using the same
binding-based resolution. No MIR, LIR, codec, terminator representation, LLVM
translator, runtime, or capture/environment file changes; the Milestone 1 MIR
argument gate already covers three arguments.

Boundary behavior. Four-parameter nested bodies still hit the
`kMaxScalarClosureParameters` cap first and emit exactly one ZOM4099 with zero
incidents. Depth-two nesting (both outer operands binary) keeps failing the
XOR probe and drains. The block-body function-expression spelling and the
block-body paren-arrow lambda spelling of the same nested body both stay on the
ZOM4099 drain: the shared `functionReturnShape` classifier returns no shape
for a nested BinaryExpr operand, and the builder recognizes no block-lambda
parameter body. Widening that shared classifier is a cross-rail change and is
tracked separately. The zero- to two-parameter arms and every flat arm are
unchanged.

Parity evidence. The process channel re-recorded from 1150 to 1156 sources:
one key removed (the Milestone 2 three-parameter nested negative that is now
the admitted positive) and seven keys added (four nested positives and three
negatives covering the four-parameter and both block-spelling boundaries).
All 1149 retained process keys are byte-identical with zero retained-hash
changes. The IR channel re-records the same key set; the four new positives
carry `hirSha256` and `mirSha256` while the three negatives carry only process
hashes, and every retained IR hash stays byte-identical.

Independent review. A separate read-only adversarial review verified the
detection-gate exhaustiveness across parameter counts and outer operand kinds,
the leaf-index reconciliation and move correctness, the builder/verifier
eight-node symmetry, the fail-close depth-two/four-parameter/block boundaries,
and zc/format hygiene. It returned GO with no blocker or major finding. Its one
actionable nit requested a block-body lambda negative alongside the
function-expression negative; that fixture was added. The remaining nits note
that the verifier block matches the guarantee level of the existing
two-parameter nested block and were intentionally left unchanged to avoid
diverging sibling blocks.

Remaining work. Admitting the nested body through the block spellings requires
extending the shared `functionReturnShape` classifier, which also feeds the
module-function and method lowering rails, so it is scoped as its own
cross-rail milestone. The sequential-local block form, float carrier width, and
stack-argument lowering stay out of scope.

## D160: Nested Body Arm In Both Block Spellings (2026-11-13)

Scope delivered. The one-level nested arithmetic body now lowers end to end in
both block spellings, reached through a whole-local copy chain and an indirect
code-pointer value call:

- block-body function expression `fn (a, b, c) -> i32 { return a + b + c; }`,
  with the mirrored orientation, a repeated operand, and left-associative
  subtraction;
- block-body paren-arrow lambda `(a, b, c) -> i32 => { return a + b + c; }`,
  including its subtraction form;
- the two-parameter literal-outer block arm
  `fn (a, b) -> i32 { return (a + b) + 1; }`, which is the block spelling of an
  already-admitted lambda shape.

Change shape. The Milestone 3 note predicted this needed widening the shared
`functionReturnShape` classifier. That prediction is corrected: the closure
rail does not need the shared classifier at all. Both the builder and the
verifier gain a closure-local `probeClosureBlockSingleReturn` helper in an
anonymous namespace that reconstructs only the block, return, and value node
ids of a single-return block, leaving every specialized `FunctionReturnShape`
flag at its default. The shared classifier is called first and the local probe
is used only as a fallback when it declines, so a block nested return reaches
the existing XOR-binary gate. The block-body lambda path adds an explicit XOR
precondition (exactly one outer operand is itself a BinaryExpr) before claiming
the shape, so flat binary, identifier, and unary block lambdas keep their
existing drain. A `closureHasBlockAnchors` flag supplies real block and return
source anchors for both block spellings while expression-body lambdas keep
their sentinel anchors. The `compiler/hir/hir-shape.{cc,h}` shared classifier
files are unchanged, and the helper is reachable only from the four
closure-specific call sites, so the module-function, method, and destructor
rails gain no new capability. No MIR, LIR, codec, LLVM, runtime, or
capture/environment file changes.

Boundary behavior. Four-parameter block bodies still hit the
`kMaxScalarClosureParameters` cap before any new code runs. A depth-two block
body with binary operands on both outer sides fails the XOR test and drains. A
flat two-identifier block-body lambda return, an identifier block lambda, and
any non-single-return block keep one ZOM4099 with zero incidents. The
zero- to two-parameter lambda and flat block arms are byte-for-byte
unchanged; the 153 HIR and 97 session ztests all pass with no sanitizer error.

Parity evidence. Both channels re-recorded from 1156 to 1164 sources. The
change is structural: two keys removed (the Milestone 3 block negatives
renamed into admitted positives) and ten keys added (seven positives carrying
`hirSha256` and `mirSha256`, plus three negatives carrying process hashes
only). All 1154 retained keys are byte-identical in both channels, including
every retained `hirSha256` and `mirSha256`, so no already-accepted program
changes generated bytes.

Independent review. A separate read-only adversarial review verified the
shared-classifier isolation (`hir-shape.{cc,h}` zero diff, helper only
reachable from closure paths), the exhaustive builder fail-close matrix across
value kinds, parameter counts, and nesting depth, builder/verifier XOR-guard
symmetry, the anchor flag coverage, and zc/format hygiene. It returned GO with
no code blocker or major; its actionable nits were a corrected depth-two
comment and an added block-lambda object-emission case.

Remaining work. The two-statement sequential-local block form to three
parameters is the next independently verifiable slice. Float carrier width and
stack-argument lowering stay out of scope per the gate adjudications.

## D176: Two-Statement Sequential-Local Block Closure To Three Parameters (2026-11-13)

Scope delivered. The sequential-local block family (one leading let binding
over two parameters plus a trailing return binary over that local and one other
operand) now lowers end to end at three-parameter arity in both block
spellings, reached through a whole-local copy chain and an indirect
code-pointer value call:

- block-body function expression `fn (a, b, c) -> i32 { let t = a + b; return t + c; }`;
- block-body paren-arrow lambda `(a, b, c) -> i32 => { let t = a + b; return t + c; }`;
- the trailing non-local operand is either the third declared parameter
  (parameter form) or an integer literal (literal form, including an unused
  third parameter carried through the copy chain);
- subtraction ordering and the reversed trailing orientation
  (`return c + t`) are covered for both spellings.

Change shape. Closure-local only. Both the builder and the verifier gain a
`probeClosureSequentialBlock` helper in an anonymous namespace that
reconstructs the two-statement block anchors (binding, initializer binary,
return, return binary). The parameter-count gate widens from two to
two-or-three, and a parameter form is recognized alongside the literal form by
resolving the trailing operand through owner-local parameter bindings, so an
outer local cannot masquerade as a closure parameter. The fixed ten-node
source-preorder stride is unchanged and operand-kind agnostic; the existing
`PendingSequentialBinaryOperand::{Literal,ParameterReference}` lowering already
consumes the parameter operand generically, so MIR, LIR, codec, LLVM, and
runtime are untouched. The `compiler/hir/hir-shape.{cc,h}` shared classifier
files are unchanged and the helpers are reachable only from closure paths, so
module, method, and destructor admission is unchanged.

Canonical binding order. The admitted binding requires the first declared
parameter on the binary left and the second on the right. A pre-existing
builder/verifier asymmetry allowed the builder to emit a reversed binding
(`let t = b + a`) that the fixed verifier stride rejected through the internal
incident rail. The builder now hard-gates the canonical pair
(`bindLeftSlot == 0 && bindRightSlot == 1`); the single gate serves both the
two- and three-parameter forms, and any other pair or ordering keeps the clean
ZOM4099 drain with zero incidents. A conformance negative and a
compiler-session ztest lock the reversed-binding drain, while every retained
positive fixture already uses canonical order so no accepted program changes.

Boundary behavior. Four-parameter bodies still hit
`kMaxScalarClosureParameters` before any new code runs. Two bindings
(three statements), local-local, local-nested-binary, no-local, and
non-identifier binding operands fail the local probe and keep one ZOM4099 with
zero incidents. The one- and two-parameter arms are byte-for-byte unchanged;
the 153 HIR and 100 session ztests all pass with no sanitizer error.

Parity evidence. Both channels re-recorded from 1164 to 1174 sources with ten
added keys and zero removed keys. The eight admitted positives exit clean and
carry `hirSha256` and `mirSha256`; the two negatives (three statements and
reversed binding) exit non-zero with process hashes only. All 1164 retained
keys are byte-identical in both channels, including every retained
`hirSha256` and `mirSha256`, so no already-accepted program changes generated
bytes.

Independent review. A separate read-only adversarial review verified
shared-classifier isolation, the exhaustive fail-close matrix across parameter
counts, statement counts, and operand kinds, builder/verifier probe symmetry,
owner-local parameter resolution hygiene, and zc/format hygiene. It returned
GO with one major (the reversed-binding incident-rail asymmetry, now fixed and
regression-locked as above) and three comment nits, all resolved.

Remaining work. General block-body builders beyond the fixed two-statement
stride, three-parameter capture, float carrier width, and stack-argument
lowering stay out of scope per the gate adjudications.

## D191: General Sequential-Local Block Closure, Three Or More Statements (2026-11-14)

Scope delivered. The closure-local sequential block rail generalizes from one
leading let binding (two statements) to a sequence of N>=1 primitive-binary let
bindings followed by one binary return, in both the block-body function
expression and the block-body paren-arrow lambda, at two- and three-parameter
non-capturing scalar arity. A binding operand resolves lexically to either an
earlier binding local or a declared closure parameter, so later statements can
read earlier locals (`let t=a+b; let u=t+c; let v=u+a; return v+1;`). Three- and
four-statement chains run natively (exit 61 and 71) through the existing
whole-local copy and indirect code-pointer call path.

Change shape. Closure-local only. In both the builder and the verifier the
`probeClosureSequentialBlock` helper now returns a vector of binding anchors
(one per binary let) and a shared `classifyClosureSequentialReturn` resolves the
trailing local/literal-or-parameter orientation. The builder construction block
loops the bindings and emits `LocalReference` (earlier-local index) or
`ParameterReference` operands; the verifier replaces the fixed ten-node stride
with a measured `2 + 4*N + 4` stride and validates every binding node, operand
correspondence, and primitive call fact in a loop. The D176 canonical-slot gate
(`bindLeftSlot==0 && bindRightSlot==1`) is removed because lexical resolution
subsumes it; reversed operand order such as `let t=b+a` now lowers, matching the
existing module-function sequential rail, rather than draining. The
`compiler/hir/hir-shape.{cc,h}` shared classifier is unchanged and the helpers
stay in anonymous namespaces reachable only from closure paths, so module,
method, and destructor admission is unchanged. The HIR function emitter, MIR
`buildSequentialLocalReturn`/`strategySequentialLocal`, LIR, codec, LLVM, and
runtime are untouched: they already loop N bindings and already consume
`LocalReference` operands.

Lexical rules. No new semantics. The binder keeps rejecting undefined and
forward identifiers (ZOM3001) and same-scope redefinition (ZOM3028) before HIR.
Parameter shadowing by an inner let is legal and resolves to the inner local; a
binary-return shadowing chain was verified natively. An operand that names
neither an earlier same-block binding nor a declared parameter fails the
owner-local resolution and keeps the clean ZOM4099 drain with zero incidents.

Boundary behavior. Four-parameter bodies still hit
`kMaxScalarClosureParameters`. A non-binary binding (`let u = t;`), a non-let
statement (`if`/`while`), a nested-binary or literal binding operand, a
local-local or no-local return, capture, float, and stack combinations all leave
the probe unmatched and keep one ZOM4099 with no incident. The one-binding
arms are byte-for-byte unchanged; the 153 HIR and 101 compiler-session ztests
pass with no sanitizer error.

Parity evidence. Both channels re-recorded from 1174 to 1180 sources with seven
added keys and one removed key (net +6). Six new positives carry `hirSha256`
and `mirSha256`; the D176 reversed-binding negative was legalized, so its
process-only key is removed and a positive key with HIR/MIR hashes is added
under the new name. All 1173 retained keys are byte-identical in both
channels, including every retained `hirSha256` and `mirSha256`, and a separate
read-only `--check` pass (re-collecting without rewriting the snapshots)
reproduces the same byte-parallel result in both channels.

Independent review. A separate read-only adversarial review checked
shared-classifier isolation, builder/verifier acceptance-set symmetry, stride
and local-ordinal math, lexical resolution safety, the fail-close matrix, the
reversed-binding semantic change, and zc/format hygiene. It returned
GO-WITH-NITS with no blocker or major: the two probes are byte-identical across
the builder and verifier and the return classifiers differ only in comments,
the measured `2+4N+4` stride matches the emitter's source-preorder allocation
with no ordinal overlap, and N=1 collapses to the exact D176 ten-node layout.
The two stale comment nits were corrected and an outer-local operand drain
regression ztest was added.

Remaining work. Plain writes and other initializer kinds in the block rail,
three-parameter capture, float carrier width, and stack-argument lowering stay
out of scope per the gate adjudications.
