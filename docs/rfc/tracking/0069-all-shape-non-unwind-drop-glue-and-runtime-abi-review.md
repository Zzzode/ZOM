# RFC 0069 Review And Implementation Tracker

## Discussion Record

RFC 0069 freezes the normal-path, non-unwind drop glue contract for every ZOM
value shape and the runtime drop ABI. The review baseline is `8b9b167c`, which
includes the PR #102 G4.1 object/union cleanup implementation and its test
alignment, the PR #100 allocator baseline, and the initial RFC 0069 draft from
PR #103.

### Round 1 review (2026-12-23)

Round 1 returned REQUEST_CHANGES with two BLOCKER findings, five MAJOR
findings, and two MINOR findings:

- B69-1 (BLOCKER): `VtableSlotLoad` had no slot role or total slot count, so
  the LIR verifier could not distinguish method, ancestor, and drop slots, and
  `lir::Vtable` had no checked relationship between `functionIndices`,
  `superVtableOrdinals`, and the drop thunk signature. The RFC had to fix a
  `VtableSlotRole` enum, a slot-load payload with `totalSlotCount` and role
  bounds, explicit fault kinds, same-function static `VtableAddr`
  cross-checking, and module-level `lir::Vtable` validation.
- B69-2 (BLOCKER): The payload storage invariant did not classify escaping by
  `CoercionSite`. The function-wide `escapingErasure` flag and the
  `allowsConstantData` check were insufficient to prevent non-trivial concrete
  erasures from reaching shared constants or escaping temporary slots. The RFC
  had to fix drop-triviality, per-site fail-closed decisions, and tests for the
  four escaping site classes.
- M69-1 (MAJOR): The `Copy+ && Linear+` owned existential producer and
  `validDropAction` predicate disagreed. Only `Copy+ && Linear-` has no dynamic
  drop action; `Copy+ && Linear+` must emit the action, and the overlay
  validator must narrow its Copy-positive rejection to the unified predicate.
- M69-2 (MAJOR): `marker_bitmap` lacked a closed bit set, ordering, width limit,
  provenance chain, and sharing argument. The fix had to pin the four core
  markers, canonical definition key byte ordering, little-endian bits `0..3`,
  zero-filled reserved bits, over-64 fail-closed behavior, checker-to-vtable
  provenance, and `VtableKey{source, principal}` sharing soundness.
- M69-3 (MAJOR): The vtable layout needed exact `lir::Vtable` fields, opaque
  method placeholder encoding, LLVM struct layout, `VtableAddr` field-3 slot-0
  semantics, ancestor slot targets, prefix offsets, and the complete
  construction and test update list.
- M69-4 (MAJOR): Zero-sized object fields or union alternatives with declared
  `deinit` needed a defined non-null aligned sentinel receiver address that
  never aliases parent aggregate storage, with an honest note that baseline
  `8b9b167c` still passes the parent slot address through
  `kZeroSizedFieldIndex`.
- M69-5 (MAJOR): The G4.3 `__zom_drop` cleanup list omitted
  `docs/plan/2026-q4.md` lines 401-402, 1632, 1651, 1683, 1686, and 1691 and
  `docs/design/remaining-work-task-list.md:290`, did not record the historical
  tracking files and that `__zom_drop_owned_panic_info` is an external
  identifier outside the exact `\b__zom_drop\b` scan predicate, and lacked
  the `git grep -n '__zom_drop'` zero-match acceptance check.
- m69-1 (MINOR): The Test Plan omitted the three expectations already updated
  by PR #102 (`error_union_construct_pos_15.check:20`,
  `error_unwrap_lowering_pos_18.check:32`, and
  `lir-legalization-test.cc:780`) and the vtable tests affected by G4.2.
- m69-2 (MINOR): The `containsOptionalObjectSemanticType` wording needed to
  state precisely that it traverses `Object`, `Tuple`, `FixedArray`, and
  `Union` but not `Nominal` fields, with `Nominal`-nested optional objects
  rejected later by the carrier/drop overlay.

### Round 2 revision (2026-12-23)

The RFC text was revised in place to address every Round 1 finding:

- B69-1: Added `VtableSlotRole` (`Method`/`Ancestor`/`Drop`),
  `VtableSlotLoadData{slotIndex, totalSlotCount, role}`, verifier bounds and
  fault kinds `VtableSlotRoleMismatch = 0x1c`,
  `VtableLayoutMismatch = 0x1d`, and
  `VtableDropThunkSignatureMismatch = 0x1e`, same-function `VtableAddr`
  cross-checks, and module-level `lir::Vtable` count/slot/signature checks.
- B69-2: Added the recursive drop-triviality rule for `allowsConstantData`,
  per-`CoercionSite` fail-closed rules for `AnnotatedInitializer`, `Return`,
  `Argument`, `AssignmentRhs`, and `AggregateField`, explicit compile reject
  and `zc::none` backstops, the escaping storage follow-up RFC, and positive
  and negative test plans for the four escaping site classes.
- M69-1: Unified the producer and `validDropAction` predicate on
  `Copy+ && Linear-` having no dynamic action, kept `Copy+ && Linear+` as a
  valid dynamic action, and recorded the current overlay validator behavior.
- M69-2: Fixed `marker_bitmap` to the four core markers in canonical definition
  key byte order at bits `0..3`, reserved zero bits `4..63`, fail-closed above
  64, checker-proof-to-`LoweringMetadata`-to-`ModuleLowerer`-to-`lir::Vtable`
  provenance, and `VtableKey{source, principal}` sharing soundness.
- M69-3: Fixed all `lir::Vtable` fields, `kNullVtableFunctionIndex`, the LLVM
  `{ i64 size, i64 align, i64 marker_bitmap, [M + A + 1 x ptr] }` struct,
  `VtableAddr` field-3 slot-0 return (`base + 24` on 64-bit), ancestor slot
  post-prefix slot-zero targets, prefix offsets `-24`/`-16`/`-8`, and the full
  construction and test update list.
- M69-4: Added the Zero-Sized Destructor Receiver Contract with a non-null,
  type-aligned module-private sentinel address never aliasing parent storage,
  recorded the `8b9b167c` parent-slot path honestly, and made the correction a
  required pre-acceptance item.
- M69-5: Added the `docs/plan/2026-q4.md` and
  `docs/design/remaining-work-task-list.md:290` cleanup items, the historical
  tracking file list, the outside-exact-predicate classification of
  `__zom_drop_owned_panic_info`, and the `git grep -n '__zom_drop'`
  zero-match check.
- m69-1: Added the PR #102 three-file test alignment with `move -> copy` and
  canonical union alternative index reasons, plus the G4.2 vtable test update
  list.
- m69-2: Corrected the `containsOptionalObjectSemanticType` traversal wording
  and recorded that `Nominal`-nested optional objects are rejected by the later
  carrier/drop overlay.
- Open Questions now contains only `- Non-blocking follow-up: ...` entries;
  the resolved zero-sized and tracking-link items were removed.

### Round 2 review returned changes (2026-12-23)

An independent read-only review of frozen commit `e2a040c6034c3576b678b1812020281709a2f080`
returned NO-GO (REQUEST-CHANGES) with two BLOCKER, eight MAJOR, and two MINOR
findings:

- B69-1 (BLOCKER): `VtableSlotLoad` still trusted a self-reported
  `totalSlotCount`, `lir::Module` had no closed `InterfaceVtableLayout` table
  by `interfaceId` (`M`, `A`, `ancestorInterfaces`, checked `M + A + 1`), and
  `lir::Vtable` was not field-by-field validated against its interface layout.
  The statement payload had to be `(destinationOrdinal,
  vtablePointerOrdinal, interfaceId, role, slotIndex)`, with typed provenance
  verification for `interfaceId` through direct `VtableAddr`, fat-pointer
  extraction, ancestor upcast, CFG joins, and block parameters, plus explicit
  rejection of missing/mismatched provenance, null method-slot calls, and
  non-`unit(pointer(0))` `Drop`-role indirect calls.
- B69-2 (BLOCKER): The erasure storage classification still relied on the
  function-wide `escapingErasure` flag and `allowsConstantData`; verified site
  and lifetime evidence had to flow explicitly through MIR/LIR with defined
  transfer/alias/move/copy/drop-triviality rules and retained safe computed
  local assignments.
- M69-1 (MAJOR): Obligation classification was not unified across projection,
  cast transfer, and resource discharge, and both Copy/Linear combinations were
  not verified through executable MIR.
- M69-2 (MAJOR): The marker bitmap was not bound to the checker requester and
  proof snapshot, and reserved bits plus concrete size/alignment were not
  validated before vtable publication.
- M69-3 (MAJOR): Null encoding was ambiguous (`UINT32_MAX` or `Maybe`),
  post-prefix addressing and count arithmetic were not exact/checked, and the
  internal thunk linkage was not a module verifier requirement.
- M69-4 (MAJOR): Zero-sized receiver identity, alignment, and mutability were
  under-specified for erasure, fixed-array elements, and direct native
  invocation, with unsupported cases not explicitly rejected.
- M69-5 (MAJOR): G4.3 cleanup did not use exact-symbol matching or precise
  exemptions, deferred RFC 0068 updating to a later reconciliation, and could
  lose the existing `lir-verifier-test` negative regression.
- M69-6 (MAJOR): Structural-object cleanup order was wrongly described as
  reverse declaration order; the authoritative order is reverse canonical
  `ObjectTypeData.fields` vector order (encoded field-name key order), aligned
  across specification, producer, and tests.
- M69-7 (MAJOR): Open Questions used wrapped continuation lines and assigned
  neither owner nor a real tracking destination to each non-blocking item.
- M69-8 (MAJOR): Coverage wording lacked a defined diff base and
  executable-line denominator for line-level measurement.
- m69-3 (MINOR): Motivation linked Chapter 14 as
  `../../spec/chapters/14-memory-management.md` instead of
  `../spec/chapters/14-memory-management.md`.
- m69-4 (MINOR): Historical baseline gaps were described as current behavior
  and the qualified optional-object boundary from item 8 was not reused
  consistently.

### Round 3 revision (2026-12-23)

- B69-1: Added the closed `InterfaceVtableLayout` module table by
  `interfaceId` with `M`, `A`, ordered `ancestorInterfaces`, and checked
  `M + A + 1`; removed statement `totalSlotCount`; defined field-by-field
  `lir::Vtable` validation; and specified typed vtable-pointer provenance
  dataflow across direct `VtableAddr`, fat-pointer extraction, ancestor
  upcast, CFG joins, and block parameters with new closed fault kinds and
  rejection of null method calls and bad `Drop` indirect-call signatures.
- B69-2: Added verified `ErasureSiteFact` records with site, storage class
  (`SharedConstant`, `LocalTemporarySlot`, `Rejected`), drop-triviality,
  storage owner, lifetime, and proof snapshot; specified move, alias, reborrow,
  copy, and safe computed local `AssignmentRhs` transition rules; removed
  reliance on the function-wide `escapingErasure` flag; and added fail-closed
  backstops and tests through MIR/LIR.
- M69-1: Added the closed `ObligationClass` table for all four Copy/Linear
  combinations and required its use by projection/fold, dynamic action
  emission, cast transfer, resource discharge, and executable MIR tests.
- M69-2: Bound `MarkerBitmapProof` to requester, context fingerprint,
  signature facts revision, marker policy revision, and coherence revision;
  added reserved-bit-zero and concrete size/alignment validation before vtable
  publication and in module/LLVM verification.
- M69-3: Fixed `kNullVtableFunctionIndex` as the sole null encoding, exact
  post-prefix slot/prefix addressing, checked count/offset arithmetic, and
  internal-linkage enforcement for drop thunks.
- M69-4: Expanded the Zero-Sized Destructor Receiver Contract with per-static
  slot identity, `max(1, align_of(T))` alignment, read-only versus writable
  mutability from the destructor receiver, coverage of erasure, fixed-array
  elements, and direct native invocation, and explicit fail-closed rejection.
- M69-5: Specified exact identifier-boundary matching, precise historical
  exemptions, same-change RFC 0068 update during G4.3, preserved negative
  regression assertions in `lir-verifier-test`, and absence checks.
- M69-6: Chose reverse canonical `ObjectTypeData.fields` vector order as the
  authoritative structural-object cleanup order and aligned goals, shape
  table, G4.1 discovery/projection/validation/HIR/LIR steps, acceptance, and
  tests, including fixtures where declaration order differs from canonical key
  order.
- M69-7: Rewrote Open Questions as four single-physical-line bullets with
  owner and tracking destination and added the Follow-Up Tracker below.
- M69-8: Defined the frozen diff base from
  `tests/coverage/implementation-series-base.txt`, the changed non-exempt
  compiler/runtime file set, the executable LCOV-line denominator, and a
  measurable 75.00 percent line-level per-file and aggregate threshold.
- m69-3: Corrected the Chapter 14 link to
  `../spec/chapters/14-memory-management.md`.
- m69-4: Labeled the baseline gaps explicitly as historical at `8b9b167c`,
  described the verified baseline in current-design prose, and reused the
  qualified optional-object boundary from item 8 throughout.

### Round 3 review returned changes (2026-12-23)

An independent read-only review of frozen commit
`531a624323493a253311ea219cab15602533d78a` confirmed six findings closed
(`M69-3`, `M69-7`, `M69-8`, and `m69-3` in RFC 0069 terms, plus `M68-1` and
`m68-1` in RFC 0068 terms) and returned NO-GO (REQUEST-CHANGES) with two
BLOCKER, five MAJOR, and three MINOR items:

- B69-1 (BLOCKER): `InterfaceVtableLayout`, `lir::Vtable`, and
  `VtableSlotLoad` used a bare `DefId` key. They must key layouts by the full
  canonical closed-interface `InterfaceInstanceId` (interface definition plus
  canonical type arguments), forbid treating a fat aggregate `{data_ptr,
  vtable_ptr}` as a vtable base, allow vtable pointers only from `VtableAddr`,
  proven fat-pointer extraction, ancestor instance pointer, or matching
  `InterfaceInstanceId` CFG block-param/join transfers, and close static
  provenance through memory loads, function arguments, function returns, and
  CFG joins.
- B69-2 (BLOCKER): Payload storage still conflated the ownership place with
  the payload slot. The RFC must separate them, prove payload lifetime per
  generation, classify drop-trivial locals, and assign rejection to the first
  stage with verified evidence.
- M69-1 (MAJOR): Cast-specific preservation of the underlying obligation and a
  complete aggregate fold were not specified; nested dynamic actions must be
  verified to reach exactly one native discharge.
- M69-2 (MAJOR): The checked proof producer and publication boundary were
  unnamed; concrete identity, marker decisions, and target layout must bind to
  authenticated metadata before LIR/LLVM validation.
- M69-4 (MAJOR): LIR must specify verified writable storage and alignment, use
  distinct live writable payloads for overlapping instances or reject them, and
  test native receiver behavior.
- M69-5 (MAJOR): The `__zom_drop` exact-match check should allow only the two
  intended test matches or avoid a contiguous spelling in the test fixtures,
  keeping the same-change allocator RFC update.
- M69-6 (MAJOR): Specify the object-specific initialization order exception
  (or canonical initialization order), define cleanup for the actual
  initialized set, and test differing order on partial initialization.
- m69-4 (MINOR): Describe the recorded baseline as implemented, cite an actual
  earlier commit for historical gaps, and preserve the qualified
  optional-object boundary.
- Bookkeeping (MINOR): Use `m69-3` and `m69-4` in the Round 2 and Round 3
  records, owner notes, and proposal history, then refresh the frozen snapshot
  hash.

### Round 4 revision (2026-12-23)

The RFC text and tracker records were revised in place to address every
remaining Round 3 finding:

- B69-1: Defined `InterfaceInstanceId {DefId interfaceDefId;
  Vector<SemanticTypeId> arguments}` from `closedInterfaceHierarchy`,
  re-keyed `InterfaceVtableLayout`, `lir::Vtable`, `VtableSlotLoad`, and
  ancestor instances by the full canonical key, and added verifier-owned typed
  `AbiProvenance` for fat pointers, references to `dyn`, vtable pointers,
  function slots, parameters/returns/locals, typed memory cells through
  `TakeAddress`/`LoadField`/`StoreField`/`ExtractField`, CFG joins/block
  parameters, and role-safe calls including fault
  `VtableCallRoleMismatch = 0x24`, explicitly rejecting fat aggregates as
  vtable bases.
- B69-2: Separated ownership place/generation from payload slot in
  `ErasureSiteFact`, defined per-generation lifetime, transfer, move,
  reassignment, and join rules, classified drop-trivial locals as
  `SharedConstant`, introduced `ErasureRejectionFact`, and assigned
  first-stage rejection to HIR for source-shape sites and ownership/MIR for
  escape or generation failures with LIR as internal backstop only.
- M69-1: Added cast-specific obligation/generation preservation through
  `DynErase`, `DynUpcast`, `UnionInject`, `CheckedPayload`, and `Identity`,
  and a complete aggregate fold retaining nested dynamic actions so each
  reaches exactly one native discharge and one LIR drop call.
- M69-2: Named `MarkerProofEngine::prove` and `MarkerProofInput::from` as the
  checked proof producer and `CheckedModuleBuilder::build`/
  `VerifiedCheckedModule`/`CheckedFactsRevision` as the publication boundary;
  defined `MarkerBitmapProof` fields for concrete identity, per-marker
  decisions and encoded digests, requester/proof snapshot, and target layout
  id/binding, validated before publication and before LLVM emission.
- M69-4: Extended LIR with verified `GlobalData` read-only/writable storage
  class, `sizeBytes`, `alignmentBytes`, `FrameSentinelStorage`, and
  `Statement::frameSentinelAddr`, explicit LLVM `private constant`/`private
  global`/`setAlignment` emission, distinct live writable payloads for
  overlapping instances or fail-closed rejection, and native receiver tests.
- M69-5: Specified the two negative fixtures at former
  `lir-verifier-test.cc:1184`/`:1241` use non-contiguous spelling (for example
  split literals) or are the only two allowed test matches, and retained the
  same-change RFC 0068 update.
- M69-6: Made source declaration order the explicit object initialization
  order exception, kept cleanup in reverse canonical `ObjectTypeData.fields`
  order over the actual flagged initialized set, skipping uninitialized
  fields regardless of canonical position, and added partial-initialization
  tests where the initialized set is not a canonical prefix or suffix.
- m69-4: Described the baseline at `8b9b167c` as implemented (including PR
  #102 `413c08e0` implementation and `a57ffd7c` tests), cited actual earlier
  commit `45ec8bfe` for historical gaps, and preserved the qualified
  optional-object boundary.
- Bookkeeping: Corrected Round 2 and Round 3 record labels to `m69-3` and
  `m69-4`, updated owner notes and Status History, and refreshed the Proposal
  SHA-256 below.

Status remains `REVIEW` with `approvers: []` and `decision: TBD`. Round 3
returned REQUEST-CHANGES (NO-GO); independent Round 4 owner review is pending.

### Round 4 independent re-review returned changes (2026-12-23)

A consolidated independent read-only re-review of frozen commit
`a6c5162e1fa82d570fd72365407a48acc08e12f7` confirmed the Round 4 revision
addressed the Round 3 findings but returned REQUEST-CHANGES with eight
remaining items (two BLOCKER-class refinements, four MAJOR items, one order
amendment, one MINOR baseline fact):

- B69-1 (BLOCKER): the provenance text blanket-required every
  `IndirectCall` to carry a `FunctionSlot`, which would wrongly reject the
  existing ordinary function-pointer/closure `IndirectCall` path at
  `compiler/lir/lir-function-lowerer.cc:874-1078`; existential payload/vtable
  loads additionally needed deterministic initialization and a paired-load
  proof, and `SemanticTypeId` needed explicit module-context authentication
  against `compiler/identity/semantic/type-id.h:47` and
  `scripts/check-module-layering.py:99-101`.
- B69-2 (BLOCKER): `SharedConstant` was gated only on drop-triviality and
  `allowsConstantData`, conflating compile-time materializability with the
  recursive zero-obligation proof; runtime-computed drop-trivial values such as
  `Second { tag }` in
  `tests/unittests/compiler/lir/dyn-mutable-return-ir-test.cc:370-388` must
  stay on per-generation local slots with replacement rebinding.
- M69-1 (MAJOR): cast transfers needed explicit legal source-to-target class
  rules; aggregate child obligations needed an unconditional retention rule
  absent outer `deinit` coverage; and `dropThunkFunction` needed a semantic
  binding to the concrete type's declared `deinit`/structured drop recipe
  beyond signature and linkage.
- M69-2 (MAJOR): the `MarkerBitmapProof` record in the checker/HIR publication
  boundary carried target `MachineLayout`, violating the `hir`/`lir`
  dependency direction; the bitmap also treated verified `Negative`/
  `Unsatisfied` decisions as fail-closed instead of clear bits.
- M69-4 (MAJOR): the zero-sized sentinel text both said the address was "only
  a destructor receiver" and used it as the erased `dyn` payload data word;
  the shared read-only exception and coexisting-instance rule needed one
  unified boundary.
- M69-5 (MAJOR): the `__zom_drop` disposition kept a second parallel track
  allowing literal fixture exemptions; the unique required rule is
  non-contiguous fixture spelling with no test exemption.
- M69-6 (MAJOR): the RFC attributed reverse canonical-key cleanup to current
  Chapter 14 text, while `docs/spec/chapters/14-memory-management.md:150`
  actually states reverse initialization order and an initialized prefix; the
  RFC must explicitly amend that clause.
- m69-4 (MINOR): the baseline marker vector was described as five entries
  migrating to six, but `compiler/type/core-distribution.cc:403-410` already
  has six subjects including `Union`; and the `45ec8bfe` history must state
  that bare union signatures were already rejected at
  `compiler/hir/build/collect-callable-header.cc:88-93`, with the missing slice
  being cleanup branches.

### Round 5 revision (2026-12-23)

All eight Round 4 re-review items were closed in the RFC text on frozen commit
`b2564d322f3ca12142878bb5fc0c36f951ad01fb`, with source facts re-read at that
frozen baseline:

- B69-1: added `SemanticTypeId` context authentication at
  frozen `b2564d32` lines 1069-1089; added the initialized-existential deterministic
  initialization plus same-slot paired-load precondition at frozen `b2564d32` lines 1406-1425;
  replaced the blanket indirect-call rule with the two-class boundary
  (ordinary function-pointer `IndirectCall` keeps the existing
  signature/carrier path; only virtual dispatch/dynamic drop requires
  `FunctionSlot`) at frozen `b2564d32` lines 1476-1502; test plan gains the matching positive and
  negative cases.
- B69-2: the recursive drop-trivial predicate now excludes nested
  existential/dynamic storage and every Linear/resource obligation
  (frozen `b2564d32` lines 1696-1715); `SharedConstant` requires both compile-time
  materializability and the recursive zero-obligation closure
  (frozen `b2564d32` lines 1805-1828); runtime-computed replacements keep a local slot and
  retire/rebind generations with the `dyn-mutable-return-ir-test.cc:370-388`
  positive case pinned (frozen `b2564d32` lines 1829-1843); the summary and coercion-site rules
  were aligned.
- M69-1: the complete fold now retains every cleanup/Linear child unless an
  outer `deinit` proves coverage (frozen `b2564d32` lines 376-400); the closed legal cast
  class-transfer table for `DynErase`/`DynUpcast`/other routes and the
  unauthorized-cross-class rejection are at frozen `b2564d32` lines 412-460; the drop thunk
  verification adds `DropRecipeBinding` semantic conformance and fault
  `VtableDropThunkBindingMismatch = 0x25` (frozen `b2564d32` lines 1273-1288, fault list at
  frozen `b2564d32` lines 1360-1368).
- M69-2: checker/HIR now publishes target-independent
  `CheckedMarkerDecisionSet` (no LIR type or `MachineLayout`) at
  frozen `b2564d32` lines 1157-1170; LIR alone binds target `MachineLayout` and builds the
  LIR-owned `MarkerBitmapProof` at frozen `b2564d32` lines 1172-1232; the three-state rule
  (Positive sets; verified Negative/Unsatisfied clears; only missing,
  unverified, error, or tampered proof fails closed) is at
  frozen `b2564d32` lines 1208-1216.
- M69-4: the receiver-vs-payload dual role is separated at
  frozen `b2564d32` lines 875-901; the single shared-sentinel boundary (immutable,
  non-observable-alias read-only only; independent slots or explicit
  fail-closed for coexisting mutable/observable instances) is at
  frozen `b2564d32` lines 903-916 and the `Owned dyn erasure` clause was unified to it.
- M69-5: the unique non-contiguous fixture rule replaces every literal
  exemption track in the disposition (frozen `b2564d32` lines 1916-1924, allowlist
  frozen `b2564d32` lines 1934-1941), the G4.3 exit criteria (frozen `b2564d32` lines 2377-2389), the
  implementation plan item 7 (frozen `b2564d32` lines 2497-2507), and the test plan
  (frozen `b2564d32` lines 2692-2706); the historical document allowlist is unchanged and
  `__zom_drop_owned_panic_info` is an external identifier outside the exact
  `\b__zom_drop\b` scan predicate, not an exemption entry.
- M69-6: the current Chapter 14:150 rule is quoted correctly and RFC 0069
  explicitly amends it to reverse canonical key order over the actual
  initialized field set (frozen `b2564d32` lines 640-670); the background, shape table,
  documentation plan (frozen `b2564d32` lines 2257-2276), and test plan (frozen `b2564d32` lines 2536-2539) now
  carry the amendment and retain differing-order plus non-prefix regression
  requirements.
- m69-4: the baseline marker vector is corrected to the implemented six
  subjects including `Union = 0x06` at frozen `b2564d32` lines 722-738; the historical
  paragraph now states the `45ec8bfe` signature rejection at
  `collect-callable-header.cc:88-93` and identifies the missing cleanup
  branches as the actual gap (frozen `b2564d32` lines 111-128).
- Open Questions were normalized to the required `- Non-blocking follow-up:`
  prefix with owner and real tracking destination on each one line.

Status remains `REVIEW` with `approvers: []` and `decision: TBD`. The Round 4
re-review returned REQUEST-CHANGES with eight items; the Round 5 revision
closes all eight, and independent Round 5 owner review is pending.

### Round 5 independent re-review returned changes (2026-12-24)

An independent read-only owner re-review of frozen Round 5 commit
`b2564d322f3ca12142878bb5fc0c36f951ad01fb` returned REQUEST-CHANGES from all
seven required owners (0/7 APPROVE). It confirmed three findings closed
(`M69-2`, `M69-5`, and `M69-6`) and left five RFC items plus one tracker
calibration item:

- B69-1 (BLOCKER): the paired `{payload, vtable}` identity proved at an
  initialized existential slot was not propagated to the consuming
  `VtableSlotLoad` result and virtual-dispatch/dynamic-drop `IndirectCall` call
  site; the call site needed an explicit same-pair receiver (`arg0`) check, exact
  call-site/role matching so only `Method` serves virtual dispatch, only `Drop`
  serves dynamic drop, and `Ancestor` is never a callee, and explicit validation
  that each `superVtableOrdinals[k]` target has the same canonical concrete
  `source` type as the child vtable.
- B69-2 (BLOCKER): the implementation plan still directed classifying
  drop-trivial locals as `SharedConstant` and the per-generation text required
  one live payload slot per generation, contradicting the slotless
  `SharedConstant` path; the Test Plan lacked a slotless `SharedConstant`
  positive and a `SharedConstant`-rejection negative for runtime-computed values
  such as `Second { tag }`.
- M69-1 (MAJOR): `foldProjectionTree` still allowed a `None` root to drop
  descendants and a `LinearOnly` root to emit root-only, and concrete type
  marker decisions were equated with `dyn I` static markers; the RFC needed the
  interface-only static marker definition, a closed legal static-weakening
  transfer table for `DynErase`/`DynUpcast` and the union/checked routes, and a
  `DropRecipeBinding` key keyed by `(concreteSourceTypeId,
  principalInterfaceId)` or `vtableOrdinal` so multiple concrete
  implementations of one interface keep separate recipes and thunks.
- M69-4 (MAJOR): the shared writable module-global sentinel clause still
  allowed a single shared writable global under a one-live-instance proof and
  contradicted the strict boundary; erased payload writability was not derived
  from the union of the concrete `deinit` receiver and every dynamic method
  receiver of the target interface and upcastable ancestors.
- m69-4 (MINOR): the baseline `8b9b167c` six-subject vector, codecs, and union
  cleanup branches were still phrased as open implementation instructions rather
  than baseline acceptance and regression invariants.
- m69-6 (MINOR): the Round 5 revision line anchors had drifted to the fault
  list, `__zom_drop` predicate, and G4.3 exit clauses instead of the named
  content; `__zom_drop_owned_panic_info` was described as exempt rather than
  outside the exact `\b__zom_drop\b` scan predicate; and the Proposal SHA-256
  must be refreshed after the final text.

### Round 6 revision (2026-12-24)

The Round 6 revision produced frozen commit
`9f72f6cf9013a127b1f9fe6da4e94768589cc5b0` on top of frozen Round 5 commit
`b2564d322f3ca12142878bb5fc0c36f951ad01fb`; no finding closed in Round 5
regressed:

- B69-1: `PairOrigin{rootStorageIdentity, ownershipGeneration}` is created by
  each initialized existential paired load and propagated through
  `VtablePointer`, `FunctionSlot`, copies, moves, joins, and parameter/return
  carriers (frozen `9f72f6cf` lines 1502-1526, frozen `9f72f6cf` lines 1527-1537, frozen `9f72f6cf` lines 1538-1554,
  frozen `9f72f6cf` lines 1555-1578, frozen `9f72f6cf` lines 1579-1590). `IndirectCall` callee and receiver rules
  are in
  frozen `9f72f6cf` lines 1591-1636: the callee needs a non-null `PairOrigin`, the call site role
  must match exactly (`Method` or `Drop`; `Ancestor` is never a callee), and
  `arg0` must be the paired payload pointer from the same initialized slot with
  `VtableProvenanceMissing`/`VtableProvenanceMismatch` on failure. Every
  ancestor target shares the child's canonical concrete source type at
  frozen `9f72f6cf` lines 1324-1329 and frozen `9f72f6cf` lines 1342-1351, with
  `VtableLayoutMismatch` on mismatch. Test Plan locks pair positives/negatives,
  role/call-site mismatches, `Ancestor`-as-callee, and ancestor source-type
  mismatch (frozen `9f72f6cf` lines 2817-2894).
- B69-2: per-generation verification is now storage-class aware
  (frozen `9f72f6cf` lines 1869-1923): `LocalTemporarySlot` binds exactly one dedicated payload
  slot and retires it on replacement, while `SharedConstant` allocates no local
  payload slot and records only the module constant datum plus both
  preconditions. The implementation plan classifies only compile-time
  materializable immutable constants with zero-obligation closure and a
  read-only receiver union as `SharedConstant` (frozen `9f72f6cf` lines 2701-2721), while
  `Second { tag }` stays on a dedicated local payload slot. Test Plan includes
  the slotless `SharedConstant` positive and `SharedConstant`-rejection
  negative (frozen `9f72f6cf` lines 2895-2925).
- M69-1: the fold now treats root classification as describing only the root's
  own direct obligation; `None` and `LinearOnly` roots retain every descendant
  component including error-union active branches unless an outer `deinit`
  proves coverage (frozen `9f72f6cf` lines 376-414, owned existential action at
  frozen `9f72f6cf` lines 415-432). Concrete marker decisions are separated from
  interface-required static existential markers
  (`requiredExistentialMarkers` at `marker-proof.cc:460-481`, existential
  branch at `marker-proof.cc:596-600`), with the closed legal static-weakening
  transfer table for `DynErase`, `DynUpcast`, `Identity`, `UnionInject`, and
  `CheckedPayload` and explicit rejection of enhancement or dropped
  undischarged `Linear` obligations (frozen `9f72f6cf` lines 433-500); resource discharge and
  `validDropAction` follow the same table plus concrete closure
  (frozen `9f72f6cf` lines 501-520). `DropRecipeBinding` is keyed by
  `(concreteSourceTypeId, principalInterfaceId)`/`vtableOrdinal`
  (frozen `9f72f6cf` lines 1360-1384), with same-interface multiple-implementation and swapped
  thunk `VtableDropThunkBindingMismatch = 0x25` tests (frozen `9f72f6cf` lines 2817-2894).
- M69-4: the shared writable module-global sentinel exception is deleted; only
  the exact immutable and strictly address-unobservable read-only zero-sized
  exception may share the read-only module-global sentinel across overlapping
  lifetimes. Every other coexisting overlapping instance gets an independent
  `FrameSentinelStorage` slot (or independent per-generation payload slot)
  guaranteeing address uniqueness for the overlap; separately, nonsimultaneous
  generations with strictly proven disjoint lifetimes may reuse one slot
  (frozen `9f72f6cf` lines 924-954, frozen `9f72f6cf` lines 956-977, frozen `9f72f6cf` lines 1056-1075). Erased payload writability
  is derived from the union of the concrete `deinit` receiver and every dynamic
  method receiver of the target interface and reachable ancestors, for
  zero-sized and nonzero-sized payloads (frozen `9f72f6cf` lines 1010-1037, frozen `9f72f6cf` lines 988-1008).
- m69-4: at frozen Round 6 commit `9f72f6cf` in the marker section, the
  six-subject vector, `builtinMarker` Union branch, marker-proof union
  structural branch, and delivered union cleanup baseline were stated as
  baseline acceptance and regression invariants (frozen lines 765-768 and
  787-810; current anchors `R69:843-846`, `R69:865-888`), and implementation
  plan item 1 recorded only remaining Chapter 14 order and zero-sized sentinel
  increments plus G4.2/G4.3 (current `R69:2885-2900`). Implementation plan
  steps 2-3 were still open instructions at `9f72f6cf` (frozen lines
  2625-2644) and were closed as baseline `8b9b167c` regression invariants in
  the Round 7 revision on frozen commit `5881e862` (current `R69:2901-2914`
  and `R69:2915-2937`).
- m69-6: every anchor in this tracker was re-derived against the final Round 6
  RFC text; `__zom_drop_owned_panic_info` is recorded as an external identifier
  that does not match the exact `\b__zom_drop\b` scan predicate, not as an
  exemption; and the Proposal SHA-256 below was recomputed from the final RFC
  file.

Status remains `REVIEW` with `approvers: []` and `decision: TBD`. The Round 5
re-review confirmed `M69-2`, `M69-5`, and `M69-6` closed and returned the six
items above; the Round 6 revision addressed each one and produced frozen commit
`9f72f6cf9013a127b1f9fe6da4e94768589cc5b0`.

### Round 6 independent re-review returned changes (2026-12-24)

An independent read-only owner re-review of frozen Round 6 commit
`9f72f6cf9013a127b1f9fe6da4e94768589cc5b0` confirmed the Round 6 direction and
returned REQUEST-CHANGES (consolidated; no per-owner APPROVE was recorded) with
six narrow internal-consistency items; the separate RFC 0068 review reached
5/5 APPROVE (GO). At frozen `9f72f6cf` the six items were:

- B69-1: at frozen `9f72f6cf` lines 1490-1525 and 1538-1548 the `PairOrigin`
  construction end did not explicitly require proving that the payload concrete
  type equals the vtable concrete source type before creating a `PairOrigin`
  for `DynErase`, `DynUpcast`, and complete pair writes (the baseline inserts
  the two words separately through `buildExistential` at
  `compiler/lir/lir-function-lowerer.cc:406-409`), and Test Plan lines
  2857-2876 lacked a construction-side payload/vtable concrete-type mismatch
  negative.
- B69-2: at frozen `9f72f6cf` lines 1946-1952 the LIR backstop unconditionally
  required a payload slot instead of validating by storage class (slotless
  `SharedConstant` with constant data pointer versus dedicated
  `LocalTemporarySlot` payload slot), and Test Plan lines 2902-2925 did not
  lock the slotless `SharedConstant` positive through the complete native
  lowering path.
- M69-1: at frozen `9f72f6cf` lines 1711-1727 still said a static `None` class
  emitted nothing and `validDropAction` rejected the action only on a `None`
  component; lines 1741-1743 required source and destination obligation classes
  to be identical; lines 658-670 and 826-834 retained the old fold text that
  allowed root classification to discard child obligations, including
  error-union active branches.
- M69-4: at frozen `9f72f6cf` lines 933-936, 956-962, 2286-2287, and
  2648-2651 plus the Test Plan did not unify the overlapping-instance identity
  rule: the exact immutable (all concrete `deinit` and target/ancestor dynamic
  method receivers shared-reference, none writable) and strictly
  address-unobservable read-only zero-sized exception may share the read-only
  global sentinel across overlapping lifetimes, while every other overlapping
  zero-sized instance needs an independent `FrameSentinelStorage` slot or must
  fail closed.
- m69-4: at frozen Round 6 commit `9f72f6cf`, implementation plan steps 2-3
  (frozen lines 2625-2644) still instructed implementing union positional
  projection, `ErrorUnion` initialization plans, tag-guarded lowering, and
  payload extraction that baseline `8b9b167c` already delivers at the source
  paths cited above; the Round 7 revision on frozen commit `5881e862` closed
  them as baseline regression invariants at current `R69:2901-2914` and
  `R69:2915-2937`, keeping only unfinished increments.
- m69-6: the Round 6 revision section at lines 469-473 omitted the
  parameter/return handoff line anchor (at frozen `9f72f6cf` lines 1538-1554),
  the baseline marker vector anchor at line 409 started at line 774 instead of
  including the `Union = 0x06` declaration lines 770-773, historical round
  wording needed its frozen commit SHA, and the Proposal SHA-256 had to be
  recomputed from the final text.

### Round 7 revision (2026-12-24)

The Round 7 revision produced frozen commit
`5881e8626cd3f0258926e2f2d8916ad9e750f3fc` on top of frozen Round 6 commit
`9f72f6cf9013a127b1f9fe6da4e94768589cc5b0`; no finding closed in earlier rounds
regressed:

- B69-1: the paired-load rule now requires at every `PairOrigin` construction
  point that the verifier first prove payload concrete type equals vtable
  concrete source type, covering complete pair writes through
  `FunctionLowerer::buildExistential` (`compiler/lir/lir-function-lowerer.cc:406-409`),
  `DynErase`, `DynUpcast`, and parameter/return `FatPointer{I}` carriers
  (frozen `5881e862` lines 1550-1567 and frozen `5881e862` lines 1579-1593; later rounds evolved
  parameter/return handoff to the authenticated `AbiPairOrigin{I}` handoff at
  current `R69:1730-1737`), with no `PairOrigin` on mismatch or
  unprovable concrete identity; Test Plan adds construction-side
  payload/vtable concrete-type mismatch negatives (frozen `5881e862` lines 2898-2981).
- B69-2: the LIR stage backstop is storage-class aware: `SharedConstant`
  verifies no payload slot and the admitted module constant datum, while
  `LocalTemporarySlot` verifies its dedicated payload slot (frozen `5881e862` lines 2005-2019,
  with storage rules at frozen `5881e862` lines 2023-2051); Test Plan locks the slotless
  `SharedConstant` positive through complete native lowering and negative
  slot-evidence mismatch cases (frozen `5881e862` lines 2982-3016).
- M69-1: all four old paragraphs were aligned to the unified root/descendant
  and static/concrete rules: G4.1 fold item 5 (frozen `5881e862` lines 658-678), union fold
  bullet (frozen `5881e862` lines 833-845), producer contract (frozen `5881e862` lines 1744-1802: static `None`
  emits no action only for a recursively drop-trivial concrete closure at
  frozen `5881e862` lines 1754-1760, `validDropAction` aligned at frozen `5881e862` lines 1769-1785, and cast
  static-view weakening limited to the closed table at frozen `5881e862` lines 1786-1802), in
  addition to the unified fold and cast sections at frozen `5881e862` lines 376-520.
- M69-4: the overlap identity rule is unified in Identity and placement
  (frozen `5881e862` lines 934-971), Single shared-sentinel boundary (frozen `5881e862` lines 973-996), the
  invariants bullet (frozen `5881e862` lines 2341-2358), implementation plan items 2-3
  (frozen `5881e862` lines 2694-2730), and the Test Plan zero-sized receiver and native tests
  (frozen `5881e862` lines 2850-2871, frozen `5881e862` lines 3022-3038): only the exact immutable (all concrete
  `deinit` and target/ancestor dynamic method receivers shared-reference, none
  writable) and strictly address-unobservable read-only zero-sized exception
  may share the read-only global sentinel across overlapping lifetimes; every
  other overlapping instance requires an independent `FrameSentinelStorage`
  slot (or independent per-generation payload slot) guaranteeing address
  uniqueness for the overlap or fails closed, and only nonsimultaneous
  generations with strictly proven disjoint lifetimes may reuse one slot.
- m69-4: implementation plan steps 2-3 rewritten as baseline `8b9b167c` PR #102
  regression invariants for object/union positional projection, `ErrorUnion`
  initialization plans, tag-guarded lowering, and extraction (frozen `5881e862` lines 2694-2707,
  frozen `5881e862` lines 2708-2730, citing `lir-drop-lowerer.cc:234-240,439-445`,
  `overlay-project.cc:321`, `compiler/ownership/facts/init.cc:201`, and
  `lir-legalization.cc:369-380`); only the remaining Chapter 14 alignment,
  zero-sized sentinel storage extension, and G4.2/G4.3 increments remain.
- m69-6: at frozen commit `5881e8626cd3f0258926e2f2d8916ad9e750f3fc`, all
  anchors were re-derived against the Round 7 RFC text; the Round 6 B69-1
  record includes the parameter/return handoff anchor (frozen `5881e862` lines 1579-1593), the
  baseline marker vector anchor is frozen `5881e862` lines 777-793 including the `Union = 0x06`
  declaration lines, historical round intros carry their frozen commit SHAs,
  and the Proposal SHA-256 below is recomputed from the final RFC file.

### Round 7 independent re-review returned changes (2026-12-24)

An independent read-only re-review of frozen Round 7 commit
`5881e8626cd3f0258926e2f2d8916ad9e750f3fc` confirmed `B69-2`
(storage-class-aware LIR backstop with slotless `SharedConstant` positive) and
`m69-4` (implementation plan steps 2-3 as baseline `8b9b167c` PR #102
regression invariants) closed. RFC 0068 and its tracker remained byte-identical
to frozen Round 6 commit `9f72f6cf9013a127b1f9fe6da4e94768589cc5b0` with their
5/5 APPROVE status unchanged. The re-review returned REQUEST-CHANGES
(consolidated; no per-owner APPROVE was recorded) on four remaining narrow
consistency items:

- B69-1: distinguish local `PairOrigin` construction, which must first prove
  payload concrete type equals vtable concrete source type, from cross-call or
  return ABI handoff (`AbiPairOrigin{I}`), where the verified ZOM call/return
  boundary transfers atomic same-pair evidence so a caller may pass or return
  only a valid pair origin and the receiver seeds a local origin without
  re-proving concrete type or requiring any vtable in that module. The Rule
  must stay compatible with the baseline zero-vtable module identity
  passthrough/return test shape (`tests/unittests/compiler/lir/dyn-mutable-return-ir-test.cc:514-529`),
  preserve same-origin binding through passthrough/storage/dispatch/upcast,
  and reject splitting one word from its pair or recombining words from
  different pairs. Test Plan must add zero-vtable module passthrough/return
  positives and cross-call unverified/recombined negatives.
- M69-1: the static `None` obligation-table row must no longer state an
  unconditional action ban, and must distinguish static classification from
  concrete/descendant obligations; `validDropAction` must agree with the
  structural `LinearOnly` action-free root and retained aggregate/error-union
  active-branch obligations; the Test Plan must stop asserting that
  `DynUpcast` keeps the same static class and instead separately verify legal
  static weakening and concrete obligation preservation. All old conflicting
  sentences must be scanned and removed.
- M69-4: five remaining sibling/instance address-independence clauses and their
  tests still lacked the exact strict read-only exception; only instances that
  are immutable across the concrete `deinit` and every target/ancestor
  interface dynamic method receiver and are strictly address-unobservable may
  share the read-only module-global sentinel across overlapping lifetimes.
  Every other coexisting instance needs independent `FrameSentinelStorage` or
  fails closed; borrowing parent aggregate storage and shared writable globals
  stay forbidden.
- m69-6: the Round 6 tracker historical statements still retained two
  conflicts: the Round 6 `M69-4` description conflated coexisting independent
  `FrameSentinelStorage` slots with nonsimultaneous strictly disjoint-lifetime
  slot reuse, and the Round 6 `m69-4` record disagreed with the Round 6
  re-review finding about implementation plan steps 2-3. Historical frozen SHAs
  and current RFC anchors also needed clearer separation.

### Round 8 revision (2026-12-24)

The RFC text and tracker were revised in place on top of frozen Round 7 commit
`5881e8626cd3f0258926e2f2d8916ad9e750f3fc`; no finding closed in earlier rounds
regressed:

- B69-1: dynamic parameter and return metadata plus the module verifier now
  authenticate `AbiPairOrigin{I}` alongside local `PairOrigin`
  (frozen `dfeedb91` lines 1518-1530). Round 8 stated that local `PairOrigin` construction points
  (`buildExistential`, local `DynErase`, local `DynUpcast`) first prove payload
  concrete type equals the vtable concrete source type; mismatch fails
  `VtableProvenanceMismatch`, unprovable identity fails
  `VtableProvenanceMissing`, and a lone first-word insert creates no pair
  (frozen `dfeedb91` lines 1555-1600). Round 9 replaces that over-broad local-resolution claim
  with the two legal construction paths in the Round 9 revision section below. Function parameter and return
  transfers use authenticated `AbiPairOrigin{I}`: a caller may pass or return
  only an operand carrying a valid `PairOrigin`, and the receiver seeds a fresh
  local `PairOrigin` without re-proving concrete type or requiring any vtable in
  its module, matching the zero-vtable passthrough/return baseline shape
  (`dyn-mutable-return-ir-test.cc:514-529`); missing evidence fails
  `VtableProvenanceMissing` and splitting or recombining words from different
  carriers/calls/generations fails `VtableProvenanceMismatch`
  (frozen `dfeedb91` lines 1612-1640), while passthrough, storage, dispatch, and upcast preserve
  the same-origin binding (frozen `dfeedb91` lines 1601-1611, frozen `dfeedb91` lines 1641-1664, frozen `dfeedb91` lines 1665-1676,
  frozen `dfeedb91` lines 1677-1722). Test Plan adds local construction mismatches, the
  zero-vtable module passthrough/return positive, and cross-call
  unverified/recombined negatives (frozen `dfeedb91` lines 2958-3055).
- M69-1: the obligation table static `None` row now distinguishes static
  classification from the verified concrete closure and retained descendant
  obligations, admitting no static root action only with a recursively
  drop-trivial, zero-Linear concrete closure and no retained descendant action
  (frozen `dfeedb91` lines 369-374); Round 9 refines the root-own versus retained
  descendant/active-branch distinction at `R69:375-380` and `R69:382-424`. The aggregate fold states that Copy-positive children may
  still carry `Linear` obligations and that an action-free structural
  `LinearOnly` root retains every child, aggregate, and error-union active-branch
  obligation (frozen `dfeedb91` lines 376-416); owned-existential logical action maximizes over
  duplicate per-field components of that existential only and never suppresses
  sibling, enclosing aggregate, or concrete child actions (frozen `dfeedb91` lines 417-438); the
  cast table limits static marker change to the closed weakening table without
  changing concrete obligations (frozen `dfeedb91` lines 439-506); resource discharge matches
  concrete/descendant actions (frozen `dfeedb91` lines 507-526). `validDropAction` and the cast
  route now agree: action-free is valid for static `None` with no concrete
  closure, structural `LinearOnly` retaining all children, and non-Copy leaf or
  other structural cases, but never when a retained aggregate or error-union
  active-branch obligation needs an action or `Linear` discharge
  (frozen `dfeedb91` lines 1787-1849, static `None` at frozen `dfeedb91` lines 1797-1803, `validDropAction` at
  frozen `dfeedb91` lines 1812-1832, cast route at frozen `dfeedb91` lines 1833-1849). Test Plan separately
  verifies each legal `DynUpcast` static weakening and unchanged concrete
  obligation/generation/recipe/bitmap, rejects static changes outside the
  closed table, enhancements, class changes beyond the table, and dropped
  obligations, and keeps the static `None`/`LinearOnly` retention tests
  (frozen `dfeedb91` lines 2958-3055).
- M69-4: the exact immutable and strictly address-unobservable read-only
  exception is now applied uniformly in the five remaining clauses and tests:
  the Zero-Sized Destructor Receiver Contract opening text (frozen `dfeedb91` lines 930-948),
  fixed-array element identity (frozen `dfeedb91` lines 1084-1097), the recorded baseline test
  obligations (frozen `dfeedb91` lines 1137-1148), G4.1 acceptance text (frozen `dfeedb91` lines 2620-2633), and
  the Test Plan zero-sized receiver and coexistence coverage
  (frozen `dfeedb91` lines 2903-2931). Each clause keeps parent aggregate storage and shared
  writable module globals forbidden and requires every other coexisting
  instance to have independent `FrameSentinelStorage` (or independent
  per-generation payload slot) or fail closed.
- m69-6: the Round 6 revision record now labels frozen commit `9f72f6cf` and its
  frozen lines separately from current R69 anchors; the Round 6 `M69-4` record
  distinguishes coexisting independent slots from nonsimultaneous
  disjoint-lifetime slot reuse (`R69:1015-1052`, `R69:1054-1077`,
  `R69:1163-1182`). The Round 6 `m69-4` record and the Round 6 re-review
  finding now honestly separate what frozen `9f72f6cf` changed (marker section
  baseline invariants at frozen lines 765-768 and 787-810, current
  `R69:843-846`, `R69:865-888`; implementation plan item 1 at current
  `R69:2885-2900`) from implementation plan steps 2-3, which remained open
  instructions at `9f72f6cf` (frozen lines 2625-2644) and were closed in Round
  7 on frozen `5881e862` at current `R69:2901-2914` and `R69:2915-2937`.
  Round 7 historical records carry frozen commit `5881e862`. The Round 7
  re-review and Round 8 revision records and the Round 8 owner verdict cells
  are Round 8 bookkeeping additions, not Round 7 findings; every Round 8 owner
  verdict cell is `PENDING`, all `R69` anchors were re-derived against the
  Round 8 RFC text, and the Proposal SHA-256 was recomputed there. The Round 9
  revision below again re-derives anchors and refreshes the hash.

### Round 8 independent re-review returned changes (2026-12-24)

An independent read-only re-review of frozen Round 8 commit
`dfeedb9196c833948d04a292ad0d9c80e29d65ef` confirmed that RFC 0068 and its
tracker remained byte-identical to frozen Round 7 commit
`5881e8626cd3f0258926e2f2d8916ad9e750f3fc` with 5/5 APPROVE (GO), that the
`round7-lint-parent` evidence was closed, and that `B69-2`, `m69-4`, `M69-2`,
`M69-5`, and `M69-6` had zero regression. The re-review returned
REQUEST-CHANGES (consolidated; no per-owner APPROVE was recorded) on four
remaining narrow consistency items:

- B69-1: the local construction proof still required every local
  `DynUpcast`/`buildExistential` to resolve a concrete type from the module
  table, which contradicts the baseline source and tests. In
  `compiler/lir/lir-function-lowerer.cc:362-409`, `upcastExistential` extracts
  the data word and source vtable word from one source carrier, either reuses
  the source table unchanged for a same-principal upcast or loads an ancestor
  slot through `vtableSlotLoad` when the principal differs, and recomposes with
  `buildExistential`; `tests/unittests/compiler/lir/dyn-upcast-ir-test.cc:236-253`
  returns parameter carriers across functions in which the concrete type is not
  known (the baseline fixture module itself contains five vtables), and
  `:111-147` exercises same-principal vtable reuse (with the binding-only
  synthetic case at `:187-204` having zero module vtables). The
  Rule must define two legal local construction paths: (1) concrete
  construction (`DynErase` or static `VtableAddr`-backed construction proving
  payload concrete type equals vtable concrete source type) and (2)
  receiver-side recomposition/upcast from an authenticated
  `PairOrigin`/`AbiPairOrigin{SubI}` source pair (same-source data plus a
  same-origin `VtableSlotLoad(Ancestor)` in the `Ancestor` role or same-principal
  weakening reusing the original vtable, through `buildExistential`'s
  inherited relation proof, with no module vtable or concrete-type resolution),
  while still rejecting cross-pair recombination and unauthenticated handoff.
  Test Plan must add the unknown-concrete receiver-side upcast positive.
- M69-1: strictly separate a root's own direct action from descendant and
  active-branch obligations: the static `None` table row must state that a
  concrete `None` root itself emits no root-level direct action while retaining
  all descendant and error-union active-branch obligations (aligned with the
  fold); the `validDropAction` wording must eliminate the self-contradiction
  between allowing action-free structural `LinearOnly`/concrete `None` roots
  and forbidding omitted descendant/active-branch/concrete existential
  obligations or undischarged `Linear`; the value-shape table nominal struct
  row must suppress field emission from a declared `deinit` only under the
  authoritative whole-aggregate coverage proof; and the closed cast table must
  include same-principal static-marker weakening (reusing the original vtable,
  preserving the underlying concrete obligation, forbidding enhancement) with
  positive and negative Test Plan coverage against
  `dyn-upcast-ir-test.cc:111-147`.
- M69-4: the value-shape table fixed-array row must include the same exact
  immutable and strictly address-unobservable read-only ZST shared-sentinel
  exception as the Zero-Sized Destructor Receiver Contract and fixed-array
  clauses; every other coexisting element still needs independent
  `FrameSentinelStorage` or fail-closed lowering, while borrowing parent
  aggregate storage and shared writable globals remain forbidden. The whole
  value-shape table must be checked for other conflicting rows.
- m69-6: T69 still misattributed Round 8 record and pending-cell bookkeeping to
  the Round 7 `m69-6` finding; Round 7 `m69-6` concerned only the two historical
  statement conflicts in the Round 6 tracker, while the Round 7 re-review and
  Round 8 revision records and Round 8 owner verdict cells belong solely to
  the Round 8 revision section.

### Round 9 revision (2026-12-24)

The RFC text and tracker were revised in place on top of frozen Round 8 commit
`dfeedb9196c833948d04a292ad0d9c80e29d65ef`; no finding closed in earlier rounds
regressed:

- B69-1: local `PairOrigin` construction now has exactly two legal paths in the
  Initialized-existential preconditions and paired load section
  (frozen `32bf112a` lines 1571-1635): concrete construction from a concrete source value
  (`DynErase` or static `VtableAddr`-backed `buildExistential` proving payload
  concrete type equals vtable concrete source type and identity), and
  receiver-side recomposition and upcast from an authenticated source pair
  (`PairOrigin` or `AbiPairOrigin{SubI}`) using source-pair data plus a
  same-origin `VtableSlotLoad` in the `Ancestor` role for a strict ancestor or
  reusing the original source vtable for same-principal static weakening
  through `FunctionLowerer::upcastExistential` and `buildExistential`
  (`compiler/lir/lir-function-lowerer.cc:362-409`), with no module vtable and
  no concrete-type resolution, matching the baseline chained upcasts and
  same-principal vtable reuse (`tests/unittests/compiler/lir/dyn-upcast-ir-test.cc:111-147`,
  `:187-204`, `:236-253`); cross-pair recombination, non-same-origin ancestor
  loads, and unauthenticated handoff remain rejected. Function parameter/return
  transfers (frozen `32bf112a` lines 1647-1679) and role-safe ancestor loads (frozen `32bf112a` lines 1680-1703)
  align with that source-pair upcast path. Test Plan adds the receiver-side
  upcast positive with unknown payload concrete type, same-principal zero-vtable
  positive, and concrete-construction and cross-pair negatives
  (frozen `32bf112a` lines 3004-3115).
- M69-1: the static `None` table row (frozen `32bf112a` lines 369-374) now states that a static
  `None` root emits no root-level direct action of its own while retaining every
  descendant and error-union active-branch obligation to be discharged by its
  own component action, and still requires `LogicalDropDynamicAction` for an
  owned existential whose concrete closure carries cleanup or `Linear`; the
  aggregate fold aligns its root-own-action and retained-obligation wording
  (frozen `32bf112a` lines 376-418). The closed cast table now includes strict-ancestor and
  same-principal `DynUpcast` static weakening, reusing the original vtable on
  the same-principal path, preserving payload/generation/recipe/bitmap and the
  concrete drop slot, and never enhancing (frozen `32bf112a` lines 441-522, route plan at
  frozen `32bf112a` lines 1879-1895); Round 10 corrects the earlier static-action preservation
  phrasing and distinguishes the destination-static-view static cleanup action
  from the unchanged concrete obligation, reused vtable, and drop slot (see the
  Round 10 revision below). The
  value-shape table nominal struct, enum, and class rows qualify declared
  `deinit`/destructor suppression by the authoritative whole-aggregate coverage
  proof (frozen `32bf112a` lines 574-576). `validDropAction` distinguishes root-own action-free
  structural `None`/`LinearOnly` roots with retained descendants from invalid
  omission of retained descendants/active branches, required concrete
  existential obligations, or undischarged `Linear` (frozen `32bf112a` lines 1851-1878). Test
  Plan adds same-principal static-weakening positives and
  enhancement/vtable-swap/non-same-origin-slot negatives (frozen `32bf112a` lines 3004-3115).
- M69-4: the value-shape table fixed-array row (frozen `32bf112a` line 578, within
  frozen `32bf112a` lines 568-583) now carries the exact immutable and strictly
  address-unobservable read-only ZST shared-sentinel exception, requires every
  other coexisting element instance to have independent `FrameSentinelStorage`
  (writable when required) or fail closed, and keeps parent aggregate storage
  borrowing and shared writable module globals forbidden; other value-shape
  table rows were checked and have no conflicting identity clause.
- m69-6: the Round 7 re-review `m69-6` bullet now records only its two Round 6
  historical statement conflicts and no longer attributes the Round 8 revision
  records or Round 8 pending cells to Round 7; the Round 8 re-review and Round
  9 revision records are added here, at the Round 9 revision time all seven
  Round 9 owner verdict cells were `PENDING`, all `R69` anchors are re-derived
  against the final Round 9 RFC text, and the Proposal SHA-256 is recomputed
  below.

### Round 9 independent re-review returned changes (2026-12-24)

An independent read-only re-review of frozen Round 9 commit
`32bf112a59dc1beed1cddf1ba5490dfdcb378cad` confirmed RFC 0068 and its tracker
remained byte-identical to frozen Round 8 commit
`dfeedb9196c833948d04a292ad0d9c80e29d65ef` with 5/5 APPROVE (GO), closed
`M69-4`, and recorded `concurrency` and `error-system` as APPROVE (7/12
required approvals passed in total, including RFC 0068's 5/5). The re-review
returned REQUEST-CHANGES (consolidated; no per-owner APPROVE beyond those two
RFC 0069 owners was recorded) on three remaining narrow items:

- B69-1: the Upcast layout clause at frozen `32bf112a` RFC lines 1489-1496
  still implied that every upcast selects the vtable through an ancestor slot
  load, contrary to baseline `compiler/lir/lir-function-lowerer.cc:388-409` and
  `tests/unittests/compiler/lir/dyn-upcast-ir-test.cc:66-81,111-147,187-204`
  where `upcastExistential` calls `vtableSlotLoad` only when the principal keys
  differ and same-principal static weakening reuses the original source vtable
  with zero `VtableSlotLoad` and zero module vtables. The clause must restrict
  ancestor slot loading to strict-ancestor upcasts
  (`targetPrincipal != sourcePrincipal`) and cross-reference same-principal
  static weakening directly reusing the original source vtable, and a full grep
  must confirm no other paragraph makes an ancestor slot load mandatory for all
  upcasts.
- M69-1: the text must distinguish the underlying concrete obligation, reused
  vtable, and drop thunk slot (unchanged through a legal static weakening) from
  the static-view-driven logical cleanup action (which may change with the
  destination static class). For a concrete value with no cleanup and no
  `Linear` obligation, same-principal Copy weakening `dyn Drawable + Copy`
  (static class `None`) to `dyn Drawable` (static class `LogicalOnly`) keeps the
  concrete obligation trivial and reuses the same vtable and drop thunk slot
  unchanged, while the destination static view must emit
  `LogicalDropDynamicAction`; frozen `32bf112a` RFC lines 419-426, 468,
  483-486, 504-510, and Test Plan 3004-3033 must not claim the static action is
  unchanged for such weakenings. In addition, frozen lines 262-273 and
  1806-1809 still stated unconditional declared `deinit` descendant
  suppression; every such statement across the text must be limited to the
  authoritative whole-aggregate coverage proof (frozen lines 325-326).
- m69-6: two tracker-history problems remained: (a) the Round 8 B69-1
  description at T69:795-798 and the matching frozen `32bf112a` RFC lines
  3081-3087 described the chained-upcast fixture as concrete-type-unknown in
  the module, while the baseline fixture module itself contains five vtables
  and only the receiving parameter functions have unknown concrete type (zero
  module vtables belongs only to the binding-only synthetic case at
  `:187-204`); and (b) the Round 8 re-review `m69-6` finding at T69:830-836
  listed future Round 9 revision records and all seven Round 9 pending verdict
  cells as Round 8 findings instead of limiting that finding to issues Round 8
  actually observed.

### Round 10 revision (2026-12-24)

The RFC text and tracker were revised in place on top of frozen Round 9 commit
`32bf112a59dc1beed1cddf1ba5490dfdcb378cad`; no finding closed in earlier rounds
regressed:

- B69-1: the Upcast layout clause (frozen `cd91c876` lines 1517-1536) now limits the constant
  ancestor slot load to strict-ancestor upcasts
  (`targetPrincipal != sourcePrincipal`) and explicitly states that
  same-principal static weakening (`targetPrincipal == sourcePrincipal`)
  performs zero `VtableSlotLoad` operations, performs no ancestor slot load, and
  reuses the original source vtable pointer unchanged
  (`tests/unittests/compiler/lir/dyn-upcast-ir-test.cc:66-81,111-147,187-204`;
  `FunctionLowerer::upcastExistential` at
  `compiler/lir/lir-function-lowerer.cc:388-409` calls `vtableSlotLoad` only
  when source and target principal keys differ). Function parameter/return
  transfers (frozen `cd91c876` lines 1687-1720), role-safe ancestor slot rules
  (frozen `cd91c876` lines 1721-1746), the Ancestor-slot-only wording (frozen `cd91c876` lines 1778-1780), and the
  Test Plan (frozen `cd91c876` lines 3059-3177) align; a full grep confirms no other paragraph
  makes an ancestor slot load mandatory for all upcasts.
- M69-1: the owned-existential action (frozen `cd91c876` lines 425-454), closed cast table row
  (frozen `cd91c876` line 482), static-weakening paragraph (frozen `cd91c876` lines 497-515), cast resource route
  (frozen `cd91c876` lines 526-539, frozen `cd91c876` lines 1925-1946), and Test Plan (frozen `cd91c876` lines 3059-3177) now
  distinguish the unchanged underlying concrete obligation, reused vtable, and
  drop thunk slot from the destination-static-view-driven logical drop action:
  for a no-cleanup, no-`Linear` concrete value, same-principal Copy weakening
  `dyn Drawable + Copy` (`None`) to `dyn Drawable` (`LogicalOnly`) keeps the
  reused vtable and its drop thunk slot unchanged while emitting
  `LogicalDropDynamicAction` through that slot, and the Test Plan explicitly
  forbids asserting the static action is unchanged. At frozen `cd91c876` the
  owned-existential paragraph (frozen RFC lines 439-445) still used mixed
  empty-slot and no-op-slot phrasing plus zero-cost performance wording; the
  Round 10 revision did not yet unify that slot encoding, and the callable
  non-null encoding unification belongs only to the Round 11 revision while
  per-concrete no-op thunk identity belongs only to the Round 12 revision. The
  guide-level explanation (frozen `cd91c876` lines 262-280), drop thunk body (frozen `cd91c876` lines 1850-1855),
  G3 landing-pad wording (frozen `cd91c876` lines 2409-2412), and value-shape table nominal rows
  (frozen `cd91c876` lines 602-604) all limit declared `deinit` descendant suppression or field
  suppression to the authoritative whole-aggregate coverage proof; a full
  suppress/deinit/destructor grep confirms no unqualified suppression statement
  remains.
- m69-6: T69:795-798 now describes
  `tests/unittests/compiler/lir/dyn-upcast-ir-test.cc:236-253` as returning
  parameter carriers across functions in which the concrete type is unknown
  while explicitly noting the baseline fixture module contains five vtables,
  with zero module vtables only at `:187-204`; T69:830-836 now records only the
  Round 8-observed `m69-6` issues and no future Round 9 records or pending
  cells. This Round 10 revision adds the Round 9 re-review and Round 10
  revision records, all seven Round 10 owner verdict cells are `PENDING`, all
  `R69` anchors are re-derived against the final Round 10 RFC text, and the
  Proposal SHA-256 is recomputed below; these additions are Round 10
  bookkeeping and are not attributed to the Round 9 finding.

### Round 10 independent re-review returned changes (2026-12-24)

An independent read-only re-review of frozen Round 10 commit
`cd91c876b2117531556a5e05cc288187b94020aa` confirmed RFC 0068 and its tracker
remained byte-identical to frozen Round 9 commit
`32bf112a59dc1beed1cddf1ba5490dfdcb378cad` with 5/5 APPROVE (GO), closed
`B69-1` (all Blockers cleared), and recorded RFC 0069 approvals from
`binder-checker`, `concurrency`, and `error-system` (3/7 RFC 0069 owners; 8/12
total including RFC 0068's 5/5). The re-review returned REQUEST-CHANGES
(consolidated; no further per-owner APPROVE was recorded) on two remaining
narrow items:

- M69-1: all drop-slot wording must be unified on a callable non-null no-op
  drop thunk for drop-trivial concrete values, consistent with the non-null
  indirect-call ABI at frozen `cd91c876` RFC lines 1413-1418, 1449-1453,
  1742-1743, and 1979-1988; frozen lines 433-444, 482, 497-515, 526-539,
  1925-1946, and Test Plan 3083-3090 mixed drop-slot encoding phrasing that did
  not match that ABI. All must be replaced, the same-principal Copy-weakening
  positive must lock reuse of the original vtable with a callable non-null
  no-op drop thunk slot, and a null/sentinel/empty drop-slot rejection negative
  must be added. In addition, frozen lines 1462-1467 (`DropRecipeBinding`) must
  select the declared `deinit` callable only when that `deinit` is the proven
  authoritative whole-aggregate coverage recipe, aligned with frozen lines
  325-332, 602-604, 1850-1855, and 2409-2412, with structural drop-plan
  fallback retaining every child obligation; all `DropRecipeBinding`/`deinit`
  occurrences must be checked.
- m69-6: two tracker-history issues remained: (a) the frozen `cd91c876` RFC
  lines 3143-3149 description of
  `tests/unittests/compiler/lir/dyn-upcast-ir-test.cc:236-253` must be
  narrowed to unknown concrete type in receiving parameter functions (the
  baseline fixture module contains five vtables), with zero module vtables only
  at `:187-204`; and (b) the Round 9 historical paragraph at T69:911-937 at
  frozen `cd91c876` cited current RFC line numbers instead of the frozen
  `32bf112a` original line numbers and included drop-slot encoding and
  performance wording that belongs to the revision record rather than the
  Round 9 finding; it must cite frozen `32bf112a` original lines and leave
  slot-encoding choices to the revision section.

### Round 11 revision (2026-12-24)

The RFC text and tracker were revised in place on top of frozen Round 10 commit
`cd91c876b2117531556a5e05cc288187b94020aa`; no finding closed in earlier rounds
regressed:

- M69-1: every drop-slot clause now uses a callable non-null drop thunk (a
  callable non-null no-op drop thunk for drop-trivial concrete values)
  consistent with the non-null indirect-call ABI: owned existential
  (frozen `4c010436` lines 425-455), cast table row (frozen `4c010436` line 483), static weakening
  (frozen `4c010436` lines 498-518), cast resource route (frozen `4c010436` lines 529-544, frozen `4c010436` lines 1936-1959), drop
  thunk declaration and validation (frozen `4c010436` lines 1423-1430), implementation plan, and
  Test Plan (frozen `4c010436` lines 3072-3196); every drop-slot clause is unified on callable
  non-null drop thunk wording, the same-principal Copy-weakening positive locks
  the reused original vtable and callable non-null no-op drop thunk slot, and the
  null/sentinel/empty drop-slot rejection negative is added. `DropRecipeBinding`
  (frozen `4c010436` lines 1461-1488) now selects `declaredDeinitTarget` only when the declared
  `deinit` is the verified authoritative cleanup recipe covering the whole
  aggregate storage and recipe, falling back to the verified canonical
  structural drop plan retaining every child obligation; a full
  `DropRecipeBinding`/`deinit` grep confirms alignment with the authoritative
  whole-aggregate proof clauses (frozen `4c010436` lines 325-332, frozen `4c010436` lines 607-609,
  frozen `4c010436` lines 1861-1866, frozen `4c010436` lines 2422-2425).
- m69-6: frozen `4c010436` lines 3159-3168 now describes the
  `tests/unittests/compiler/lir/dyn-upcast-ir-test.cc:236-253` chained-upcast
  fixture as unknown concrete type in the receiving parameter functions, notes
  the baseline fixture module contains five vtables, and assigns zero module
  vtables only to `:187-204`; the Round 9 historical section now cites frozen
  `32bf112a` RFC original lines and contains no drop-slot encoding or
  performance wording. This Round 11 revision adds the Round 10 re-review and
  Round 11 revision records, all seven Round 11 owner verdict cells are
  `PENDING`, all `R69` anchors are re-derived against the final Round 11 RFC
  text, and the Proposal SHA-256 is recomputed below.

### Round 11 independent re-review returned changes (2026-12-24)

An independent read-only re-review of frozen Round 11 commit
`4c010436150ebe5072bfc2a959ecbd7a2187379c` confirmed RFC 0068 and its tracker
remained byte-identical to frozen Round 10 commit
`cd91c876b2117531556a5e05cc288187b94020aa` with 5/5 APPROVE (GO), and recorded
RFC 0069 approvals from `binder-checker`, `concurrency`, and `error-system`
(3/7 RFC 0069 owners; 8/12 total including RFC 0068's 5/5). The re-review
confirmed the non-null drop-slot encoding, the null/sentinel/empty drop-slot
rejection negative, the `DropRecipeBinding` authoritative whole-aggregate
coverage proof, and the five-vtable baseline/receiving-parameter-function
description passed. It returned REQUEST-CHANGES (consolidated; no further
per-owner APPROVE was recorded) on the two remaining narrow items:

- M69-1: the drop thunk body clause at frozen `4c010436` RFC lines 1876-1877
  still allowed drop-trivial concrete types to share one callable non-null
  no-op thunk, and the sharing/reuse wording across the RFC needed a full
  sweep so each drop-trivial concrete type identity has its own independent
  callable non-null internal no-op drop thunk; reuse must be limited to
  multiple interface vtables or same-principal weakening views of that same
  concrete type identity, and sharing or reusing any drop thunk (including a
  no-op thunk) across different concrete type identities must be rejected by
  the LIR module verifier. Test Plan must lock the positive where two
  distinct drop-trivial concrete types each bind an independent callable
  non-null no-op drop thunk and the negative where cross-concrete reuse of a
  no-op drop thunk is rejected.
- m69-6: the Round 10 revision record at frozen `4c010436` T69:968-976 cited
  line 482 for the DynUpcast table row even though that current line was
  DynErase, and backfilled the Round 10 history with the later callable
  non-null no-op slot wording; frozen `cd91c876` RFC lines 439-445 then still
  contained mixed empty-slot and no-op-slot phrasing plus zero-cost
  performance wording, so the Round 10 record must honestly record that frozen
  state and leave the encoding unification to Round 11 and per-concrete no-op
  thunk identity to its own revision.

### Round 12 revision (2026-12-24)

The RFC text and tracker were revised in place on top of frozen Round 11 commit
`4c010436150ebe5072bfc2a959ecbd7a2187379c`; no finding closed in earlier rounds
regressed:

- M69-1: each drop-trivial concrete type identity now has its own independent
  callable non-null internal no-op drop thunk, and reuse is allowed only across
  multiple interface vtables or same-principal weakening views of that same
  concrete type identity; sharing or reusing any drop thunk (including a
  no-op thunk) across different concrete type identities is rejected by the
  LIR module verifier. This is locked across the owned-existential action
  (`R69:425-461`), cast table row (`R69:489`), static weakening and cast
  resource route (`R69:504-529`, `R69:540-560`, `R69:1966-1994`), drop thunk
  declaration and validation (`R69:1439-1451`, `R69:1482-1514`), thunk body
  and implementation plan (`R69:1902-1907`, `R69:2965-2973`), and Test Plan
  (`R69:3117-3253`); a full grep over the requested `no-op|noop|share|shared|
  single|canonical|reuse` terms confirms no clause permits a single no-op
  thunk shared by multiple different drop-trivial concrete types. Test Plan
  adds the positive where two distinct drop-trivial concrete types each bind
  an independent callable non-null internal no-op thunk while one concrete
  type reuses its own no-op thunk across multiple interface vtables and
  same-principal Copy weakening views, and the negative where cross-concrete
  reuse of a no-op drop thunk is rejected by the LIR module verifier.
- m69-6: the Round 10 revision record now cites the current DynUpcast row
  (`R69:489`) and honestly records that frozen `cd91c876` RFC lines 439-445
  still used mixed empty-slot and no-op-slot phrasing plus zero-cost
  performance wording, with callable non-null encoding unification recorded
  only in Round 11 and per-concrete no-op thunk identity only in Round 12;
  anchor references are semantically revalidated against the final Round 12
  RFC text. This Round 12 revision adds the Round 11 re-review and Round 12
  revision records, all seven Round 12 owner verdict cells are `PENDING`, and
  the Proposal SHA-256 is recomputed below.

### Round 12 independent re-review returned changes (2026-12-24)

An independent read-only re-review of frozen Round 12 commit
`d363f3f407ed17c8a280145e22f953a12f3e7525` confirmed RFC 0068 and its tracker
remained byte-identical to frozen Round 11 commit
`4c010436150ebe5072bfc2a959ecbd7a2187379c` with 5/5 APPROVE (GO), confirmed
RFC 0069 `M69-1` was closed, and recorded RFC 0069 approvals from
`binder-checker`, `concurrency`, `error-system`, `ir-backend`,
`runtime-memory`, and `verification` (6/7 RFC 0069 owners; 11/12 total
including RFC 0068's 5/5). Only `spec-audit` returned REQUEST-CHANGES on one
remaining `m69-6` historical-documentation item:

- m69-6: the Round 10 status row at frozen `d363f3f4` RFC line 3402 still
  backfilled the later callable non-null slot encoding into the frozen
  `cd91c876` Round 10 history, whose owned-existential static cleanup
  paragraph (frozen `cd91c876` lines 439-445) still used mixed empty-slot and
  no-op-slot phrasing and whose actual frozen Test Plan wording is at frozen
  `cd91c876` lines 3084-3089 (frozen `cd91c876` line 3326 is the frozen
  Round 10 Status History row, not Test Plan wording); the row must record
  frozen `cd91c876` actual content, and the Round 7 historical record
  at frozen `d363f3f4` T69:603-608 cited current live line ranges for the
  superseded payload/vtable concrete-type equality proof instead of frozen
  `5881e862` original lines 1550-1567 and 1579-1593, while all other Round
  1-12 historical `R69` references must be audited against their frozen
  commits or current live text.

### Round 13 revision (2026-12-24)

The RFC text and tracker were revised in place on top of frozen Round 12 commit
`d363f3f407ed17c8a280145e22f953a12f3e7525`; every RFC 0069 normative line
before Status History remains byte-identical, so all Round 12 approvals have
zero regression and zero line-number drift:

- m69-6: RFC 0069 changed only its Status History table. The Round 10 row was
  corrected to record frozen `cd91c876` actual content (strict-ancestor versus
  same-principal upcast separation, owned-existential static cleanup action
  with mixed empty-slot and no-op-slot wording at frozen `cd91c876` lines
  439-445, authoritative whole-aggregate `deinit` coverage conditions in
  guide/table/thunk/G3, and T69 Round 8/9 corrections) without backfilling the
  Round 11 encoding unification; at frozen `fa90d67c` the Round 10 row had also
  mislabeled frozen `cd91c876` line 3326 as Test Plan wording even though
  frozen `cd91c876` line 3326 is the frozen Round 10 Status History row, while
  the actual frozen Test Plan wording is frozen `cd91c876` lines 3084-3089,
  corrected in Round 14; every Round 1-12 status row was checked
  against its frozen commit, and the Round 13 row was appended. In the
  tracker, T69:603-608 now cites frozen `5881e862` lines 1550-1567 and
  frozen `5881e862` lines 1579-1593 and notes the later authenticated `AbiPairOrigin{I}` handoff at
  current `R69:1730-1737`; all Round 1-12 historical `R69` references were
  audited, evolved clauses now cite their frozen commits and lines, and
  remaining live anchors were semantically validated against the current RFC
  text. This Round 13 revision adds the Round 12 re-review and Round 13
  revision records, all seven Round 13 owner verdict cells are `PENDING`, and
  the Proposal SHA-256 is recomputed below.

### Round 13 independent re-review returned changes (2026-12-24)

An independent read-only re-review of frozen Round 13 commit
`fa90d67c1a5c5d227f2f00807c533b68c372a28f` confirmed RFC 0068 and its tracker
remained byte-identical to frozen Round 12 commit
`d363f3f407ed17c8a280145e22f953a12f3e7525` with 5/5 APPROVE (GO), and recorded
RFC 0069 approvals from `binder-checker`, `concurrency`, `error-system`,
`ir-backend`, `runtime-memory`, and `verification` (6/7 RFC 0069 owners; 11/12
total including RFC 0068's 5/5), with RFC 0069 normative text unchanged and no
open normative findings. `M69-1` and the original `m69-6` Round 10 attribution
and Round 7 `5881e862` evidence were confirmed closed; only `spec-audit`
returned REQUEST-CHANGES on one residual `m69-6` historical line-attribution
mislabel:

- m69-6: the Round 10 status row at frozen `fa90d67c` RFC lines 3402 and 3405
  and tracker lines 1159-1160 and 1178-1179 labeled frozen `cd91c876` line
  3326 as Test Plan wording, but frozen `cd91c876` line 3326 is the frozen
  Round 10 Status History row; the actual frozen Test Plan evidence is frozen
  `cd91c876` lines 3084-3089. The mislabel must be corrected without treating
  frozen `cd91c876` line 3326 as Test Plan evidence.

### Round 14 revision (2026-12-24)

The RFC text and tracker were revised in place on top of frozen Round 13 commit
`fa90d67c1a5c5d227f2f00807c533b68c372a28f`; every RFC 0069 normative line
before Status History remains byte-identical:

- m69-6: Round 14 corrects the frozen `cd91c876` chapter attribution. Frozen
  `cd91c876` line 3326 is the frozen Round 10 Status History row, while the
  actual frozen Test Plan wording is frozen `cd91c876` lines 3084-3089. RFC
  0069's Round 10 Status History row now cites frozen `cd91c876` lines
  3084-3089; the Round 13 Status History row records that frozen `fa90d67c`
  had mislabeled frozen `cd91c876` line 3326 as Test Plan wording and that
  Round 14 corrected it to frozen `cd91c876` lines 3084-3089; the Round 14
  Status History row records the zero normative-body change and completed
  frozen chapter/section attribution audit. The tracker's Round 12
  re-review and Round 13 revision records now distinguish frozen `cd91c876`
  line 3326 (Round 10 Status History row) from the actual frozen Test Plan
  wording at frozen `cd91c876` lines 3084-3089; all frozen `(commit, line)`
  citations were checked against actual Markdown section headings and live
  `R69` anchors were semantically revalidated. This Round 14 revision adds
  the Round 13 re-review and Round 14 revision records, all seven Round 14
  owner verdict cells are `PENDING`, and the Proposal SHA-256 is recomputed
  below.

Status remained `REVIEW` with `approvers: []` and `decision: TBD` after the
Round 14 revision. The Round 13 independent re-review confirmed RFC 0068
remains byte-identical with 5/5 APPROVE (GO), confirmed RFC 0069 normative
text unchanged with no open normative findings, and recorded `binder-checker`,
`concurrency`, `error-system`, `ir-backend`, `runtime-memory`, and
`verification` as APPROVE (6/7 RFC 0069 owners; 11/12 total including RFC
0068's 5/5); only `spec-audit` returned REQUEST-CHANGES on the `m69-6`
residual frozen line-attribution mislabel, which the Round 14 revision closed.

### Round 14 independent re-review approved (2026-12-24)

On 2026-12-24 the Round 14 independent read-only final review of frozen commit
`472be616a3112b4355ea212e6e3a97447b5e01d1` returned 7/7 APPROVE for RFC 0069
(`binder-checker`, `concurrency`, `error-system`, `ir-backend`,
`runtime-memory`, `spec-audit`, `verification`), confirming `m69-6` closed and
leaving no open findings; combined with RFC 0068's 5/5 APPROVE, the final
result is 12/12 APPROVE (GO). RFC 0069 advanced from `REVIEW` to `ACCEPTED`
on 2026-12-24 with `approvers` covering all seven required owners and
`decision` pointing to this tracker's Decision Record.

| Proposal SHA-256 | `917aca42b9d2f01715e21295b61b0115592fa243cb397fdafde911043deff81c` |
|---|---|

## Review Tracker

Status: ACCEPTED (2026-12-24). Round 1 was a consolidated review that returned
REQUEST-CHANGES; no per-owner verdict was recorded individually in that pass.
Round 2 was a consolidated independent review that returned REQUEST-CHANGES
(NO-GO) with the findings recorded above; no per-owner verdict was recorded
individually in that pass either. Round 3 was a consolidated independent
review that confirmed six findings closed and returned REQUEST-CHANGES (NO-GO)
with the remaining findings recorded above. The Round 4 independent
re-review of frozen `a6c5162e` was consolidated and returned REQUEST-CHANGES
with the eight items recorded in the Round 4 section above; no separate
per-owner Round 4 verdict was emitted in that pass. The Round 5 independent
re-review of frozen `b2564d32` confirmed `M69-2`, `M69-5`, and `M69-6` closed
and returned REQUEST-CHANGES from all seven required owners (0/7 APPROVE) on
the six items recorded in the Round 5 re-review section above. The Round 6
revision closed those items and produced frozen commit `9f72f6cf`; the Round 6
independent re-review confirmed the Round 6 direction and returned
REQUEST-CHANGES (consolidated; no per-owner APPROVE was recorded) on the six
narrow items recorded in the Round 6 re-review section above. The Round 7
revision closed those items and produced frozen commit `5881e862`; the Round 7
independent re-review of `5881e862` confirmed `B69-2` and `m69-4` closed and
returned REQUEST-CHANGES (consolidated; no per-owner APPROVE was recorded) on
the four remaining items `B69-1`, `M69-1`, `M69-4`, and `m69-6` recorded in the
Round 7 re-review section above. The Round 8 revision closed those items and
produced frozen commit `dfeedb91`; the Round 8 independent re-review of
`dfeedb91` confirmed RFC 0068 remains byte-identical with 5/5 APPROVE (GO),
`round7-lint-parent` closed, and `B69-2`, `m69-4`, `M69-2`, `M69-5`, `M69-6`
had zero regression, and returned REQUEST-CHANGES (consolidated; no per-owner
APPROVE was recorded) on the four remaining items `B69-1`, `M69-1`, `M69-4`,
and `m69-6` recorded in the Round 8 re-review section above. The Round 9
revision closed those items and produced frozen commit `32bf112a`; the Round 9
independent re-review of `32bf112a` confirmed RFC 0068 remains byte-identical
with 5/5 APPROVE (GO), closed `M69-4`, and recorded `concurrency` and
`error-system` as APPROVE (7/12 required approvals passed in total, including
RFC 0068's 5/5), returning REQUEST-CHANGES (consolidated) on the three
remaining items `B69-1`, `M69-1`, and `m69-6` recorded in the Round 9 re-review
section above. The Round 10 revision closed those items and produced frozen
commit `cd91c876`; the Round 10 independent re-review of `cd91c876` confirmed
RFC 0068 remains byte-identical with 5/5 APPROVE (GO), closed `B69-1` (all
Blockers cleared), and recorded `binder-checker`, `concurrency`, and
`error-system` as APPROVE (3/7 RFC 0069 owners; 8/12 total including RFC
0068's 5/5), returning REQUEST-CHANGES (consolidated) on the two remaining
items `M69-1` and `m69-6` recorded in the Round 10 re-review section above.
The Round 11 revision closed those items and produced frozen commit `4c010436`;
the Round 11 independent re-review of `4c010436` confirmed RFC 0068 remains
byte-identical with 5/5 APPROVE (GO), confirmed the Round 11 drop-slot
encoding, `DropRecipeBinding` coverage proof, and baseline description passed,
and recorded `binder-checker`, `concurrency`, and `error-system` as APPROVE
(3/7 RFC 0069 owners; 8/12 total including RFC 0068's 5/5), returning
REQUEST-CHANGES (consolidated) on the two remaining items `M69-1` and `m69-6`
recorded in the Round 11 re-review section above. The Round 12 revision closed
those items and produced frozen commit `d363f3f4`; the Round 12 independent
re-review of `d363f3f4` confirmed RFC 0068 remains byte-identical with 5/5
APPROVE (GO), confirmed RFC 0069 `M69-1` closed, and recorded `binder-checker`,
`concurrency`, `error-system`, `ir-backend`, `runtime-memory`, and
`verification` as APPROVE (6/7 RFC 0069 owners; 11/12 total including RFC
0068's 5/5), returning only `spec-audit` REQUEST-CHANGES (consolidated) on the
`m69-6` historical-documentation item recorded in the Round 12 re-review
section above. The Round 13 revision closed that item and produced frozen commit
`fa90d67c`; the Round 13 independent re-review of `fa90d67c` confirmed RFC 0068
remains byte-identical with 5/5 APPROVE (GO), confirmed RFC 0069 normative text
unchanged with no open normative findings, and recorded `binder-checker`,
`concurrency`, `error-system`, `ir-backend`, `runtime-memory`, and
`verification` as APPROVE (6/7 RFC 0069 owners; 11/12 total including RFC
0068's 5/5), returning only `spec-audit` REQUEST-CHANGES (consolidated) on the
`m69-6` residual frozen line-attribution mislabel recorded in the Round 13
re-review section above. The Round 14 revision corrects that mislabel; the
Round 14 independent read-only final re-review of frozen `472be616` returned
APPROVE from all seven required owners and closed `m69-6`, and RFC 0069
advanced to `ACCEPTED` on 2026-12-24.

| Owner | Round 1 verdict | Round 2 verdict | Round 3 verdict | Round 4 re-review verdict | Round 5 verdict | Round 5 re-review verdict | Round 6 verdict | Round 7 verdict | Round 8 verdict | Round 9 verdict | Round 10 verdict | Round 11 verdict | Round 12 verdict | Round 13 verdict | Round 14 verdict | Evidence / notes |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| binder-checker | PENDING | REQUEST-CHANGES (consolidated) | REQUEST-CHANGES (consolidated) | REQUEST-CHANGES (consolidated; M69-2 layering/three-state) | PENDING | REQUEST-CHANGES (consolidated; M69-1 static/concrete markers, m69-4) | REQUEST-CHANGES (consolidated; M69-1) | REQUEST-CHANGES (consolidated; M69-1) | REQUEST-CHANGES (consolidated; M69-1) | REQUEST-CHANGES (consolidated) | APPROVE | APPROVE | APPROVE | APPROVE | APPROVE | Round 10, Round 11, Round 12, and Round 13 APPROVE recorded; Round 14 corrects only frozen cd91c876 line/chapter attribution with normative body byte-identical; Round 14 final re-review APPROVE (7/7 GO). |
| concurrency | PENDING | REQUEST-CHANGES (consolidated) | REQUEST-CHANGES (consolidated) | REQUEST-CHANGES (consolidated; M69-1/M69-4/M69-6) | PENDING | REQUEST-CHANGES (consolidated; M69-1/M69-4) | REQUEST-CHANGES (consolidated; M69-1/M69-4) | REQUEST-CHANGES (consolidated; M69-4) | REQUEST-CHANGES (consolidated; M69-4) | APPROVE | APPROVE | APPROVE | APPROVE | APPROVE | APPROVE | Round 9, Round 10, Round 11, Round 12, and Round 13 APPROVE recorded; Round 14 corrects only frozen cd91c876 line/chapter attribution with normative body byte-identical; Round 14 final re-review APPROVE (7/7 GO). |
| error-system | PENDING | REQUEST-CHANGES (consolidated) | REQUEST-CHANGES (consolidated) | REQUEST-CHANGES (consolidated; M69-1/M69-4) | PENDING | REQUEST-CHANGES (consolidated; M69-1/M69-4) | REQUEST-CHANGES (consolidated; M69-1/M69-4) | REQUEST-CHANGES (consolidated; M69-1) | REQUEST-CHANGES (consolidated; M69-1) | APPROVE | APPROVE | APPROVE | APPROVE | APPROVE | APPROVE | Round 9, Round 10, Round 11, Round 12, and Round 13 APPROVE recorded; Round 14 corrects only frozen cd91c876 line/chapter attribution with normative body byte-identical; Round 14 final re-review APPROVE (7/7 GO). |
| ir-backend | PENDING | REQUEST-CHANGES (consolidated) | REQUEST-CHANGES (consolidated) | REQUEST-CHANGES (consolidated; B69-1/B69-2/M69-2/M69-5) | PENDING | REQUEST-CHANGES (consolidated; B69-1/B69-2/M69-1/M69-4) | REQUEST-CHANGES (consolidated; B69-1/B69-2/M69-1/M69-4/m69-4) | REQUEST-CHANGES (consolidated; B69-1/M69-1) | REQUEST-CHANGES (consolidated; B69-1/M69-1) | REQUEST-CHANGES (consolidated) | REQUEST-CHANGES (consolidated) | REQUEST-CHANGES (consolidated) | APPROVE | APPROVE | APPROVE | Round 12 and Round 13 APPROVE recorded; Round 14 corrects only frozen cd91c876 line/chapter attribution with normative body byte-identical; Round 14 final re-review APPROVE (7/7 GO). |
| runtime-memory | PENDING | REQUEST-CHANGES (consolidated) | REQUEST-CHANGES (consolidated) | REQUEST-CHANGES (consolidated; B69-2/M69-1/M69-4) | PENDING | REQUEST-CHANGES (consolidated; B69-2/M69-1/M69-4) | REQUEST-CHANGES (consolidated; B69-2/M69-4/m69-4) | REQUEST-CHANGES (consolidated; M69-4) | REQUEST-CHANGES (consolidated; M69-4) | REQUEST-CHANGES (consolidated) | REQUEST-CHANGES (consolidated) | REQUEST-CHANGES (consolidated) | APPROVE | APPROVE | APPROVE | Round 12 and Round 13 APPROVE recorded; Round 14 corrects only frozen cd91c876 line/chapter attribution with normative body byte-identical; Round 14 final re-review APPROVE (7/7 GO). |
| spec-audit | PENDING | REQUEST-CHANGES (consolidated) | REQUEST-CHANGES (consolidated) | REQUEST-CHANGES (consolidated; M69-5/M69-6/m69-4) | PENDING | REQUEST-CHANGES (consolidated; m69-4/m69-6) | REQUEST-CHANGES (consolidated; m69-4/m69-6) | REQUEST-CHANGES (consolidated; m69-6) | REQUEST-CHANGES (consolidated; m69-6) | REQUEST-CHANGES (consolidated) | REQUEST-CHANGES (consolidated) | REQUEST-CHANGES (consolidated) | REQUEST-CHANGES (consolidated) | REQUEST-CHANGES (consolidated) | APPROVE | Round 13 returned REQUEST-CHANGES (consolidated) on m69-6 residual frozen cd91c876 line/chapter attribution (cd91c876 line 3326 is Status History, Test Plan is 3084-3089); Round 14 corrects the Round 10 and Round 13 Status History rows and tracker attribution and adds Round 13 re-review/Round 14 records; Round 14 final re-review APPROVE, closing m69-6. |
| verification | PENDING | REQUEST-CHANGES (consolidated) | REQUEST-CHANGES (consolidated) | REQUEST-CHANGES (consolidated; B69-1/B69-2/M69-1/M69-2/M69-4/M69-5/M69-6/m69-4) | PENDING | REQUEST-CHANGES (consolidated; B69-1/B69-2/M69-1/M69-4) | REQUEST-CHANGES (consolidated; B69-1/B69-2/M69-1/M69-4) | REQUEST-CHANGES (consolidated; B69-1/M69-1/M69-4) | REQUEST-CHANGES (consolidated; B69-1/M69-1/M69-4) | REQUEST-CHANGES (consolidated) | REQUEST-CHANGES (consolidated) | REQUEST-CHANGES (consolidated) | APPROVE | APPROVE | APPROVE | Round 12 and Round 13 APPROVE recorded; Round 14 corrects frozen citation attribution and reruns frozen-line/section-heading and semantic anchor validation; Round 14 final re-review APPROVE (7/7 GO). |

## Follow-Up Tracker

This table is the tracking destination named by the RFC 0069 Open Questions.
Each non-blocking item has an owner and remains open after this review cycle.

| Item | Owner | Destination | Status |
|---|---|---|---|
| Per-local union role disambiguation | ir-backend | `FunctionLowerer::resolveLocalCarriers`/`localSuccesses` in a follow-up implementation change tracked by this RFC's G4.1 follow-up | OPEN |
| 32-bit vtable and marker bitmap layout | ir-backend | Separate target-layout RFC before enabling 32-bit targets | OPEN |
| Cross-scope or heap-boxed owned `dyn` payload storage | runtime-memory | Separate owned-`dyn` storage RFC | OPEN |
| Cross-module or FFI shared vtable/thunk visibility | ir-backend | Separate ABI decision when such values are admitted | OPEN |

## Decision Record

Accepted on 2026-12-24. The Round 14 independent read-only final review of
frozen commit `472be616a3112b4355ea212e6e3a97447b5e01d1` returned APPROVE from
all seven required owners (`binder-checker`, `concurrency`, `error-system`,
`ir-backend`, `runtime-memory`, `spec-audit`, `verification`), confirming
`m69-6` closed with no open findings; combined with RFC 0068's 5/5 APPROVE,
the final result is 12/12 APPROVE (GO). RFC 0069 advanced from `REVIEW` to
`ACCEPTED` with `approvers` covering all seven required owners and `decision`
pointing to this record. The four non-blocking follow-up items remain tracked
in the Follow-Up Tracker.

## Implementation Tracker

- Baseline `8b9b167c` on develop contains PR #102 merged on 2026-12-23
  (`413c08e0` implementation and `a57ffd7c` test alignment) as the G4.1
  object/union drop cleanup slice. It adds the Union structural marker subject
  and alternative step, object/union drop-component discovery and positional
  projections, optional-object HIR rejection, tag-guarded union lowering, and
  the associated tests.
- PR #102 test alignment updates are already present at baseline:
  `tests/conformance/expectations/hir/11-error/error_union_construct_pos_15.check:20`
  and `error_unwrap_lowering_pos_18.check:32` change `return move` to
  `return copy` because structural union marker proof makes copyable error
  unions Copy-positive; `tests/unittests/compiler/lir/lir-legalization-test.cc:780`
  changes `positionalField(1, ...)` to `positionalField(0, ...)` because the
  aliased error-union payload uses canonical alternative index 0.
- PR #100 merged on 2026-12-23 supplies the hosted allocator baseline from RFC
  0068; it does not implement G4.2 or G4.3.
- G4.1: the PR #102 baseline at `8b9b167c` delivers the six-entry structural
  subject set including `Union = 0x06`, the union alternative step `0x07`
  codecs, object/union drop-component discovery and positional projections,
  qualified optional-object HIR rejection, reverse canonical field cleanup,
  and tag-guarded union lowering. What remains before G4.1 is complete is the
  Zero-Sized Destructor Receiver Contract correction (baseline `8b9b167c`
  still passes the parent aggregate slot address through
  `kZeroSizedFieldIndex`) and the same-change Chapter 14:150 order amendment
  alignment with differing-order and non-prefix partial-initialization
  regressions; the baseline subjects and codecs are acceptance invariants, not
  open implementation work.
- G4.2: not started. The unified obligation classification complete fold with
  root-class/descendant decoupling and error-union active-branch retention,
  concrete-versus-static marker separation and the closed static-weakening
  cast table, cast-specific obligation preservation, verified `ErasureSiteFact`
  place/generation and storage-class-aware payload-slot flow (slotless
  `SharedConstant` only under both preconditions plus read-only receiver union;
  `LocalTemporarySlot` with per-generation slot and runtime-computed
  replacement rebinding), `InterfaceVtableLayout` keyed by full closed
  `InterfaceInstanceId` with context-authenticated `SemanticTypeId`, typed
  provenance-verified `VtableSlotLoad` with `PairOrigin` constructed only
  after payload-concrete-type and vtable-concrete-source-type equality,
  call-site same-pair receiver and role/call-site matching, ancestor
  same-concrete-source-type validation, storage-class-aware LIR backstop
  (`SharedConstant` slotless constant datum versus dedicated
  `LocalTemporarySlot` slot), vtable prefix words and drop slot with
  `DropRecipeBinding` keyed by `(concreteSourceTypeId, principalInterfaceId)`/
  `vtableOrdinal`, target-independent `CheckedMarkerDecisionSet` publication
  plus LIR target bitmap assembly and the three-state bit rule, verified
  writable storage with no shared writable module sentinel (a shared read-only
  sentinel only under the exact immutable address-unobservable exception,
  independent `FrameSentinelStorage` for all other overlaps) and
  receiver-union-derived erased payload writability, LLVM struct/global
  emission, and zero-sized/native receiver coverage are pending.
- G4.3: not started. `__zom_drop` removal, same-change RFC 0068 update, the
  preserved negative regression whose two fixtures use mandatory
  non-contiguous spelling with zero exact-symbol test matches (no literal
  exemption track), the planning and design-note cleanup list, precise
  exact-symbol grep exemptions limited to the historical documents listed in
  the proposal, and the acceptance check are pending after G4.1 and G4.2.
- The Chapter 14:150 structural-object ordering amendment (reverse canonical
  field-key order over the actual initialized set) is a required same-change
  spec edit with differing-order and non-prefix partial-initialization
  regression coverage; it is documented in the RFC and this tracker but no
  source or spec file is modified by this docs-only branch.
- The present review revision leaves every RFC 0069 normative line before
  Status History byte-identical to frozen Round 13 commit
  `fa90d67c1a5c5d227f2f00807c533b68c372a28f` and changes only that Status
  History table plus this tracker under `docs/rfc/**`; no source code is
  modified and RFC 0068 plus its tracker remain byte-identical to frozen Round
  13 commit. The RFC remains in REVIEW pending independent Round 14 owner
  review. The Round 14 change is a single docs-only commit on top of frozen
  `fa90d67c1a5c5d227f2f00807c533b68c372a28f`.
- The acceptance change on 2026-12-24 updates only `docs/rfc/**` (this RFC's
  frontmatter and Status History, this tracker, and the RFC index); every RFC
  0069 normative line before Status History remains byte-identical to frozen
  Round 14 commit `472be616a3112b4355ea212e6e3a97447b5e01d1`, and no source code
  or implementation contract is modified.
