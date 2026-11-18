# RFC 0066 Review And Implementation Tracker

## Discussion Record

RFC 0066 defines the declaration-level intrinsic channel and the narrow
generic handle-method opening that let the core library declare `Task<T>` and
its spawn/join operations in ordinary ZOM source. It replaces the withdrawn
compiler-owned synthetic Task direction (RFC 0060 tracker decisions D273 and
D274), which was blocked by two hard constraints verified in source: the body
checker holds a const `CheckerIdentityAuthority` and cannot mint DefIds, and
the marker authority cannot attach a negative-Copy proof to a nominal with no
parsed impl declaration.

Governing constraints come from RFC 0025: intrinsic selection uses verified
identity only, each intrinsic family needs its own accepted RFC, and a public
core API is a ZOM wrapper over a private compiler-admitted declaration.

## Review Tracker

Status: ACCEPTED (2026-11-16). One agent review per required owner; a genuine
APPROVE is recorded only after the owner's review returns it. Every owner
returned REQUEST-CHANGES in round 1 and APPROVE in round 2 after the revision.

| Owner | Round 1 verdict | Round 2 verdict | Round 2 evidence |
|---|---|---|---|
| lexer-parser | REQUEST-CHANGES | APPROVE | All three MAJORs verified resolved against source: ast-domain role enum next to the generated ast::Abi with the parseExternAbi precedent, body-less FunctionDecl schema extension wired to gen_ast.py and parser coverage, ZOM2109-ZOM2111 free and fully matrixed. One non-blocking NIT on the `ffi::` root wording, fixed in the final pass. |
| binder-checker | REQUEST-CHANGES | APPROVE | Both MAJORs closed: R6 names NonScalarCarrier 0x02, the three triplicated gate sites, the carrier extension rather than reuse, and the substitution helpers; the Move receiver spelling `#[zom::param::move] this` is used at every declaration. All nine NITs closed; the i64-typed receiver-slot clarification was added in the final pass. Two advisory NITs, both addressed. |
| ir-backend | REQUEST-CHANGES | APPROVE | The G3 HIR-builder ZOM4099 guard is specified on the existing rejectHirCapability rail with drain-layer tests and G4 removal; compiler/mono cloner arms and the two closed role-to-symbol switches are named; every tag (MIR 0x08/0x09, LIR 0x0c, faults 0x13/0x0a, facts 0x17/0x18) independently re-verified free. No residual risk beyond the closed-enum compile-time fail-closed construction. |
| runtime-memory | REQUEST-CHANGES | APPROVE | All four MAJORs closed: the Move plus public join declaration, the three explicit core distribution enumeration sites with digest regeneration, the ast-enum owning layer, and the RFC 0025 trust-anchor reconciliation with per-role checklist answers. Two NITs (chapter 14 filename, enum-qualified fault names) fixed in the final pass. |
| spec-audit | REQUEST-CHANGES | APPROVE | The dated D274 withdrawal entry and the RFC 0060 follow-up-6 re-ownership resolve the governance contradiction; the enum layering and all five NITs are fixed, including the Pair checker-only wording, the zom:: rename, the chapter inventory, and the Zig prior-art spelling. Remaining chapter-14 filename NIT fixed in the final pass; check-rfc has zero 0066 findings. |
| verification | REQUEST-CHANGES | APPROVE | Gate tiers now match engineering-efficiency.md literally (full gate plus repo-lint for G0/G3/G4, light for G1/G2) and the conformance-grammar label with yml fixtures is named as a distinct gate. All five NITs closed; the sentinel re-aim timing wording was refined in the final pass. |

## Decision Record

Accepted on 2026-11-16 after two independent review rounds with fresh-context
owner agents. The accepted design is the declaration-level intrinsic channel
in RFC 0066: the core library declares `Task<T>` and its spawn/join operations
in `core/src/core/task.zom`; the compiler binds bodies through
`ast::CoreIntrinsicRole` facts attached to DefIds inside the trusted core
crate identity; selection is identity-based in every phase after parsing; the
narrow owner-generic Move-receiver method opening is the only generic-method
widening. The G0-G4 slice plan, gate tiers, diagnostics, and acceptance
criteria in the RFC are normative. The D273 compiler-owned Task option stays
withdrawn per the D274 entry in the RFC 0060 tracker.

## D277 Amendment Record (2026-11-16)

TechLead directive D277 authorized G0 and set four delivery boundaries:
additive-only schema changes with per-line golden justification; a fixed
digest participation rule with a tripwire; the cross-layer full gate for G0
without downgrade; and the three open questions remaining non-blocking.

The same directive required the receiver-mode extension point to be designed
once rather than deferred to RFC 0063. The RFC amendment adds:

- R3 now fixes the canonical field as `Maybe<ast::CoreIntrinsicRole>` on
  `OverloadHeader` (role id only; source locations stay in the checker record
  and never enter a digest), the exact presence-byte encoding, the stable
  binding schema tripwire entry, and a golden-prefix test requiring every
  pre-existing record to gain exactly one `0x00` byte with an unchanged
  prefix.
- R10 fixes the complete `zom::param` vocabulary: Move, Shared, and Mutable
  map onto the existing canonical `ReceiverShape` tags 0x01-0x03; only the
  Move arm is implemented for generic methods, and enabling the two borrowed
  arms is proven to be additive over AST, binder, codec, and checker with no
  migration. An exhaustive-tag schema test and an unknown-member negative
  test are G0 acceptance items.

All factual claims in the amendment were verified against live source:
`ReceiverShape` tags in `scripts/generate-canonical-header-syntax-schema.py`,
the checker `ReceiverMode` and `ParameterMode` enums in
`compiler/checker/facts/signature-facts.h`, and the two raw-text
`zom::param::move` recognition sites in the parser and binder producers.

## Round 1 Revision Record (2026-11-16)

All blocking findings were addressed in the RFC 0066 rewrite; no finding was
rejected without a recorded reason.

- Role enum moved to the ast domain as `ast::CoreIntrinsicRole` next to
  `ast::Abi`; parser maps spelling to the enum like `parseExternAbi`; binder
  and checker consume the same table. R1 and R2 now state the layering
  explicitly.
- G0 includes the body-less `FunctionDecl` payload-word schema extension,
  generated-table refresh, dumper, parser coverage, and spec chapter 16/17
  updates. The Motivation claim about body-less forms was corrected.
- R8 defines ZOM2109, ZOM2110, and ZOM2111 with the full malformed-argument
  matrix and the ZOM2089/ZOM2095 precedence rule.
- Syntax renamed from `lang::intrinsic` to `zom::intrinsic` everywhere,
  matching the documented tool-attribute roots.
- Every join declaration now reads
  `public fn join(#[zom::param::move] this) -> T`; R5 pins the attribute as
  the sole Move source and phrases the ZOM4056 chain as G4 end-state only.
- R6 names NonScalarCarrier 0x02, the exact join-instance slot layout, the
  carrier extension (ground generic args, Class kind, receiver position),
  the three synchronized gate sites, the substitution helpers, and
  `ReceiverAdjustmentStep::MoveValue (0x07)` as a G2 producer.
- R7 adds the G3 HIR-builder ZOM4099 guard with a drain-layer acceptance
  test, the two closed role-to-symbol switches, the mono cloner impact, and
  corrected name-selection wording.
- R2 step 5 records the RFC 0025 reconciliation: the core crate identity,
  hashed distribution, and session role registry are declared the complete
  trust anchor, with the RFC 0025 per-role checklist answered per entry.
- R3 states the digest-authority-wide codec blast radius and all-producers
  one-change requirement; R4 picks binder/checker edition gating and the
  signature-input key threading.
- R9 separates the reusable intrinsic channel from the Move-only method
  opening and states that RFC 0063 needs its own borrowed-receiver
  widening.
- The Test Plan applies the cross-layer full gate and repo-lint to G0/G3,
  the light tier to G1/G2, names the conformance-grammar label and yml
  fixtures, red-first ordering, regen-lit, the sentinel re-aim, the
  four-channel sweep, and the LLVM/Linux/name-length constraints.
- The plan enumerates the three core distribution sites and digest
  regeneration in step 6.
- RFC 0060 tracker carries the dated D274 withdrawal entry; RFC 0060
  follow-up 6 is amended so RFC 0066 owns the nominal/intrinsic replacement
  and RFC 0062 keeps only marker grammar.

## Implementation Tracker

The ordered slice plan is G0 (channel plumbing), G1 (owner-generic method
signatures), G2 (narrow Move-receiver calls), G3 (spawn/join checked facts plus
the HIR inter-slice guard), and G4 (task IR lowering, mono arms, and native
evidence), followed by the core distribution landing and the RFC 0060
reconciliation close.

### G0 (channel plumbing)

- G0a/G0b landed in `a4576aad`: the ast `CoreIntrinsicRole` and
  `FunctionBodyForm` enums, the trailing `FunctionDecl` payload words, the
  token-only parser normalization, diagnostics ZOM2109/ZOM2110/ZOM2111, the
  ANTLR tail action, and the grammar corpus fixtures 21-26.
- G0c landed in `8daedde9`: the canonical `CoreIntrinsicRole` enum, the
  trailing `OverloadHeader` field, the producer/verifier handling, and the
  digest and golden-prefix tripwires.
- G0d landed in `448011b8`: the checker `IntrinsicDeclaration` and the
  trailing `CallableSignature` field, the fail-closed Toolchain Core plus exact
  2026 edition gate (ZOM4137), the session-scoped `IntrinsicRoleRegistry`
  shared across module builds (ZOM4139, including cross-module conflicts), the
  codec tripwire, and binder/body-inventory attribute-subtree pruning so
  attribute arguments never enter name resolution or body-fact requirements.
  ZOM4138 stays reserved until the G3 role contract matcher lands.
- G0e landed the spec and cross-layer gate. Chapters 16 (section 16.6.3) and
  17 define the declaration-level intrinsic contract and its EBNF, with the
  parser-coverage ownership map extended for the two new grammar productions.
  Conformance adds the non-core rejection case and AST, diagnostics, and grammar
  expectations for the full intrinsic fixture set. The cross-layer full gate is
  green: repo-lint (the identity architecture gate was realigned to the
  intrinsic overload field first), the process and IR corpus parity channels
  (re-recorded and byte-parallel), and the full sanitizer ctest suite. G0 is
  complete.

### G1 (owner-generic method signatures)

- Landed in `3f872433`. A callable member of a generic nominal now gets an
  owner-then-method `visibleGenericParameterIds` set across its parameter,
  return, and raises `SourceTypeBuilder` call sites, reusing the existing
  `buildSourceGenericParameters(owner)` and `enclosingDefinitionOwner`
  pattern. Owner kinds are gated to Class/Struct/Interface/Enum/Error. The
  published `CallableSignature.genericParameters` stays method-only; owner
  parameters extend builder visibility only. Types are content-addressed, so
  non-owner types intern identically and every pre-existing signature stays
  byte-identical. The Move receiver already worked from G0. Light gate only:
  signature-facts, generic-nominal, and marker-proof binaries green.

### G2 (narrow Move-receiver calls) and G2b (join-once obligation)

- G2 landed in `47dee165`. The three synchronized classifiers (enclosing
  receiver check, diagnostic name resolver, `concreteMethodCallShape`) admit
  the narrow Move-self call on a ground generic nominal through the
  `#[zom::param::move] this` receiver, substituting via the shared
  `nominalTypeSubstitutions` helper. The by-value argument carrier is extended
  to ground generic args, Class kind, and receiver position, and the call
  publishes the first `ReceiverAdjustmentStep::MoveValue (0x07)`. Every other
  generic-method shape keeps its ZOM4125 drain; the admitted Move shape still
  drains HIR ZOM4099 because the HIR builder lowers only Shared and Mutable
  receivers.
- G2b landed in `c14e75f9`. A pure AST-structural pre-pass
  (`rejectJoinOnceViolations`) enforces the join-once obligation before any
  body fact is produced, emitting the single ZOM4095 concurrency head with the
  six condition-specific notes ZOM4140 and ZOM4142-ZOM4146 through the same
  Producer::Call + InvalidOperation lifecycle as the bounded-diamond gate.
  ZOM4141 stays deliberately unused: a call-bearing loop is rejected earlier as
  ZOM4096 by the ownership surface admission, so a body-layer loop note is
  structurally unreachable. The lit fixture `task_join_repeated_neg_70` pins
  ZOM4095 plus ZOM4145 end to end.

### G3 (spawn and join checked facts plus the HIR inter-slice guard)

- G3a landed in `3ec53259`: the node-keyed `TaskSpawnFactMap` (group Spawn
  0x17) and `TaskJoinFactMap` (group Join 0x18) with full canonical codec
  produce/verify symmetry, the closed requirement-group allowlist extended
  from 22 to 24 families, and the `buildTaskIntrinsicFacts` producer. Two
  codec ztests pin the round trip and tamper rejection.
- G3b landed in `e8e30b90`: `intrinsicRoleContractMatches` enforces the closed
  role contracts in the signature stage. `task_join` is `(i64) -> i64` and
  `task_spawn` is `(fn(i64) -> i64, i64) -> <nominal over one ground i64>`;
  receiver, raises, method generics, non-value parameter modes, width, and
  handle-shape mismatches fail as the ZOM4138 source diagnostic and skip
  publication rather than invariant. The i64 carrier and the nominal
  `Task<i64>` handle are therefore enforced at the signature boundary, never
  relaxed to make a fixture compile.
- `6d11cff7` added the G3c/G3d implementation handoff that owned the remaining
  three slices and recorded the rejected D-324 path.
- G3c-1 landed in `aeb407ac`. A full session cannot observe the Spawn/Join
  facts because HIR rejects the body-less intrinsic callee before the staged
  checked-fact repository is published, so the body-checker
  `GenericNominalFixture` gains an optional extra core source and retargets
  the `BodyChecker` at that Toolchain/Core module. The change is additive:
  with no extra core the constructor and the sole-user-module target are
  byte-identical to the prior path, so the twelve existing suites are
  untouched. The direct-call carrier admits only the zero-index TaskSpawn
  entry argument through its declared function type; the TaskSpawnFact
  independently carries the entry DefId. One ztest drives the production
  BodyChecker and asserts one verified Spawn and one verified Join fact whose
  embedded argument/handle nodes differ from their call nodes.
- G3c-2 landed in `45777e5d`. The `rejectTaskIntrinsicWhitelistViolations`
  pre-pass runs alongside join-once, before any body fact is produced, and
  validates the temporary spawn whitelist: same-module entry (defense in
  depth because intrinsics cannot be exported), non-capturing entry, and an
  entry body with no `UnsafeBlockExpr` (the only unsafe construct reachable
  inside a function subtree). A violation is the single ZOM4095 head carrying
  the new ZOM4147 `TaskSpawnWhitelistNote`, not an invariant; genuinely
  malformed structure still fails closed through the producer invariant, and
  a wrong-width argument keeps its ordinary ZOM4009 mismatch. ZOM4147 is
  registered across the diagnostic catalog, the checker source X-macro, and
  the checker architecture gate's ordered table and note partition, and is
  asserted by two negative ztests rather than parked in the reservations
  file.
- G3d landed in `cbf71170`. The R7 inter-slice guard in the HIR builder
  iterates the verified call facts and, only for a `DirectCallable` whose
  resolved callee `CallableSignature.intrinsic` is present, rejects the
  enclosing executable definition through `rejectHirCapability`
  (`UnsupportedSourceConstruct`, projected to ZOM4099). The gate reads
  strictly the callee signature's intrinsic field, so ordinary non-intrinsic
  direct calls and method or primitive calls are unaffected; a missing owner
  still fails closed as InvalidFact. Because the production session lowers
  only user-package modules while intrinsics are restricted to the
  Toolchain/Core component, no CLI or lit path can reach this guard; two
  ztests drive the production CheckedModule-to-HirBuilder chain directly on
  the verified core module for the spawn-only and join-only shapes. G4
  deletes this guard when the task nodes land.
- `c104fa68` completed the AST and grammar expectations for the G2/G2b drain
  fixtures `move_self_generic_call_hir_drain_neg_69` and
  `task_join_repeated_neg_70`, and `b76f2fee` refreshed both corpus parity
  snapshots for the now 1189-source corpus.

G3 cross-layer full gate (run once at the batch boundary, never per slice):

- Incremental sanitizer build clean; the build tree is current with HEAD.
- Full `ctest --preset default`: 324 of 324 pass in 905.62 s. The suite
  registers 325 tests; `linux-native-sandbox-integration` is excluded because
  its delegated-cgroup wrapper requires a cgroup v2 hierarchy and this host
  mounts cgroup v1, the same documented limitation recorded for G0e. The
  object-emission CLI suite, including every `--reject-case`, the ANTLR
  conformance-grammar oracle, and the privileged task-runtime integration,
  all pass.
- `bash scripts/run-repo-lint.sh`: 42 of 42 checks pass with zero failures,
  including the checker, identity, and IR architecture gates and their
  self-tests, the stable binding schema tripwire, spec alignment, and the
  diagnostic coverage gate (222 emitted codes, 29 tracked reservations).
- Corpus parity over 1189 sources: one `--record` followed by one byte-parallel
  `--check` on both the process channel and the IR (`--dump-hir`/`--dump-mir`)
  channel, then the tool self-test. Both re-recorded snapshots are byte
  identical to pre-gate backups, proving deterministic output with no
  unanticipated accept/drain flip.
- The `reject-spawn-consumer` sentinel needs no re-aim. A direct run still
  fails closed with the surface-admission ZOM4095 on the `spawn` keyword
  (plus the secondary ZOM4098 expression-statement drain) and zero ZOM4099:
  the G3d guard is not on this path, so its drain layer neither moved nor
  flipped green. Whether the `spawn` keyword stays as sugar or is removed in
  favor of the intrinsic call remains the non-blocking open question in the
  RFC; the re-aim is deferred to G4 only if a later slice turns this case
  green.
- Net G3 test change: eleven new ztests and zero removed, plus the two drain
  fixtures across their AST, diagnostics, and grammar expectation files. The
  whole post-G0e G1-G3 family adds twenty-two ztests and removes none.
- Three standalone build-free CI jobs fail only on pre-existing branch debt
  outside this RFC: `check-rfc`, `check-internal-versioning`, and
  `check-diff-hygiene` flag RFC 0048/0053/0054/0057/0058/0059 files that are
  byte-identical across the entire G3 diff. RFC 0066 itself has zero
  findings, and the debt is left untouched per scope discipline rather than
  folded into this slice.

G3 is complete. G4 (task IR lowering, mono arms, and native evidence) is not
started. Its prerequisites were re-verified against current source: the
MIR `MirTerminatorKind` ends at 0x07 so 0x08/0x09 are free, the LIR
`TerminatorKind` ends at 0x0b so ExternCall 0x0c is free, and the LIR
verification fault 0x13 and translation fault 0x0a slots are free; the
mono `instance-cloner.cc` terminator switch is exhaustive and therefore
forces the new arms at compile time; the freestanding runtime already
publishes `__zom_task_spawn` and `__zom_task_join` as `extern "C"` symbols
inside the fixed `__zom_` link domain; and the LLVM translator currently
emits only ExternalLinkage definitions, so the lazy extern declaration path
is genuinely new work. The remaining RFC steps after G4 are the core
distribution landing and the RFC 0060 reconciliation.
