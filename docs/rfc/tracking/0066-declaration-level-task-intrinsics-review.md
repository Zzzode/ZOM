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
