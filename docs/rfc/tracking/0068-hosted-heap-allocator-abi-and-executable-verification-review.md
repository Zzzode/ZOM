# RFC 0068 Review And Implementation Tracker

## Discussion Record

RFC 0068 defines the hosted managed heap allocator ABI delivered by the ZOM
runtime archive (`runtime/alloc.{h,c}`), the LIR runtime declaration
authentication, the LLVM required-symbol reporting, the hosted executable link
plan, and the ELF/Mach-O executable inspector. The Phase G1 implementation
landed in PR #100 before formal review; this tracker records the review of the
formal RFC text on top of baseline `8b9b167c`.

### Round 1 review (2026-12-23)

Round 1 returned REQUEST_CHANGES with two MAJOR findings and three MINOR
findings:

- M68-1 (MAJOR): Repository Impact omitted the `ir-backend` path family for the
  hosted link plan and executable inspector
  (`compiler/artifact/link/hosted-link-plan.{h,cc}`,
  `compiler/artifact/publication/executable-inspector.{h,cc}`,
  `compiler/artifact/CMakeLists.txt`, `tools/zomc/zomc-native.cc`) and omitted
  the fixture and signature-facts source test paths from the `verification`
  row.
- M68-2 (MAJOR): Open Questions carried a process note about assigning tracking
  links and did not use the `- Non-blocking follow-up: ...` form accepted by
  `scripts/check-rfc.py` for accepted RFCs; source `new`/`delete` was already
  a Non-Goals item and should be represented by `None` once the process note
  is removed.
- m68-1 (MINOR): The raw-clone TLS wording said raw tasks have no TLS.
  `runtime/task/task-linux.c:96-98` shows clone is issued without
  `CLONE_SETTLS`, so a raw task shares the creator's TLS pointer without an
  independent TLS block; libc TLS state is unsafe there, not absent.
- m68-2 (MINOR): The 32-bit sentinel wording attributed safety to not rejecting
  live pointers by their top bit. `runtime/alloc.c:88-99` shows
  `isSentinelShape` accepts an address only when its two's-complement negation
  is nonzero and an exact power of two; on 32-bit 3G/1G user spaces the tested
  sentinel values stay in the kernel range and do not collide with live user
  pointers.
- m68-3 (MINOR): Test Plan did not name the actual conformance fixture paths
  and implied `ZOM2056`, `ZOM3002`, and `ZOM4127` were allocator-specific
  codes. The actual fixtures are
  `tests/conformance/expectations/ast/04-expressions/reserved_delete_neg_01.check`
  (`delete`, shared parser code `ZOM2056`),
  `tests/conformance/expectations/diagnostics/05-statements/return_new_local_reference_escape_neg_50.check`
  (`new`, shared checker code `ZOM3002`), and the `ZOM4127` extern/FFI path
  through `compiler/checker/facts/signature-item-bindings.cc` and
  `tests/conformance/expectations/diagnostics/20-ffi/extern_unsupported.check`.

### Round 2 revision (2026-12-23)

The RFC text was revised in place to address every Round 1 finding:

- M68-1: Repository Impact now includes the `ir-backend` hosted link plan,
  executable inspector, artifact CMake list, and native CLI wiring paths, and
  the `verification` row adds `tests/fixtures/fake-linker-fixture.c` and
  `tests/unittests/compiler/checker/facts/signature-facts-source-test.cc`. The
  five required owners remain unchanged.
- M68-2: The tracking-link process note was removed and Open Questions is now
  `None`; source-level `new`/`delete` remains in Non-Goals and the source
  rejection path remains fail-closed.
- m68-1: The raw-clone wording now states the shared creator TLS pointer,
  missing independent TLS block, and unsafe libc TLS state, and the Security
  And Safety Impact wording was aligned.
- m68-2: The sentinel paragraph now describes the exact `isSentinelShape`
  negative-power-of-two check and the 3G/1G non-collision property without
  claiming top-bit rejection.
- m68-3: Test Plan now names the concrete fixture paths and the real `ZOM4127`
  reading path, and states that `ZOM2056`, `ZOM3002`, and `ZOM4127` are shared
  diagnostic codes rather than allocator-specific diagnostics.

### Round 2 review returned changes (2026-12-23)

An independent read-only review of frozen commit `e2a040c6034c3576b678b1812020281709a2f080`
returned NO-GO (REQUEST-CHANGES) with one MAJOR and two MINOR findings:

- M68-1 (MAJOR): Repository Impact still omitted `tools/zomc/zomc-internal.h`
  (`ir-backend`), `docs/design/ir/README.md` and
  `docs/design/remaining-work-task-list.md` (`spec-audit`), and the three
  conformance file paths named in the Test Plan (`verification`). Test Plan
  also omitted `link-hosted-link-plan-test` defined at
  `tests/unittests/compiler/artifact/CMakeLists.txt:2`.
- m68-1 (MINOR): Raw-clone wording was not unified on missing independent
  hosted thread state (because clone without `CLONE_SETTLS` shares the
  creator's TLS pointer), and the tracker needed an explicit note that future
  source edits must synchronize the stale comments at
  `runtime/alloc.h:30` and `tests/unittests/runtime/CMakeLists.txt:29` (this
  docs branch changes no source).
- m68-4 (MINOR): Executable Inspection did not precisely state the inspector's
  symbol filtering, exact-name matching, runtime-domain unresolved-reference
  rule, or uniqueness counting against
  `compiler/artifact/publication/executable-inspector.cc:107, :379, :624`:
  ELF global/weak filtering and cross-symbol-table counting, Mach-O external
  `N_EXT` filtering, and duplicate/missing outcomes.

### Round 3 revision (2026-12-23)

- M68-1: Repository Impact now adds `tools/zomc/zomc-internal.h` to the
  `ir-backend` row, `docs/design/ir/README.md` and
  `docs/design/remaining-work-task-list.md` to the `spec-audit` row, and the
  three explicit conformance paths to the `verification` row. Test Plan adds
  `link-hosted-link-plan-test` with its `cmake` definition line. The five
  required owners remain exactly the table's owner column.
- m68-1: Non-Goals, Hosted Thread And Build Requirements, and Security And
  Safety Impact now use the unified missing-independent-hosted-thread-state
  wording with the shared creator TLS pointer. Implementation Tracker records
  the future source-comment synchronization obligation for `runtime/alloc.h:30`
  and `tests/unittests/runtime/CMakeLists.txt:29` without changing source in
  this docs revision.
- m68-4: Executable Inspection now specifies exact full-name matching for
  tracked definitions, runtime-prefix matching for undefined runtime
  references, ELF `STB_GLOBAL`/`STB_WEAK` filtering and shared counting across
  all `SHT_SYMTAB`/`SHT_DYNSYM` sections, Mach-O STAB exclusion and `N_EXT`/
  `N_UNDF`/`N_SECT` rules, and the resulting
  `UnresolvedRuntimeReference`/`MissingRequiredSymbol`/`DuplicateRequiredSymbol`
  outcomes.

### Round 3 review returned partial approval (2026-12-23)

An independent read-only review of frozen commit
`531a624323493a253311ea219cab15602533d78a` evaluated the RFC per owner and
returned changes because of one remaining MINOR finding; Round 3 confirmed
`M68-1` and `m68-1` closed.

- runtime-memory: APPROVE.
- concurrency: APPROVE.
- verification: APPROVE.
- ir-backend: REQUEST-CHANGES due to m68-4.
- spec-audit: REQUEST-CHANGES due to m68-4.
- m68-4 (MINOR): Executable Inspection summary wording at lines 292-309 still
  said "any" and "non-local" undefined symbols, which did not match the exact
  inspector rules against
  `compiler/artifact/publication/executable-inspector.cc:107, :379, :577,
  :624`: ELF `STB_GLOBAL`/`STB_WEAK` filtered records only, Mach-O external
  `N_EXT` non-STAB records only, and an extra Mach-O `LC_SYMTAB` symbol-table
  load command (or missing/undersized command or out-of-range table offsets)
  fails as `MalformedImage` before record counting.

### Round 4 revision (2026-12-23)

- m68-4: Executable Inspection summary now names the eligible records: ELF
  `STB_GLOBAL`/`STB_WEAK` and Mach-O external `N_EXT` non-STAB
  (`(type & 0xe0) == 0`) records, excluding every ELF binding other than
  `STB_GLOBAL`/`STB_WEAK` (including `STB_LOCAL`) and non-external or STAB
  Mach-O records from undefined rejection and uniqueness counting; the undefined
  runtime reference wording now refers to eligible undefined symbol records.
  Mach-O inspection now states that exactly one `LC_SYMTAB` is accepted and a
  second `LC_SYMTAB` load command (or missing table, undersized command, or
  out-of-range table offsets) fails `MalformedImage` before record counting.
  The Security And Safety Impact wording was aligned to eligible undefined
  runtime reference records.

Status remains `REVIEW` with `approvers: []` and `decision: TBD`. Round 3
returned REQUEST-CHANGES with three owner approvals and two owner returns due
to m68-4; independent Round 4 owner review is pending.

### Round 4 independent re-review returned changes (2026-12-23)

A consolidated independent read-only re-review of frozen commit
`a6c5162e1fa82d570fd72365407a48acc08e12f7` confirmed the Round 4 revision mostly
closed m68-4 but found one residual MINOR wording contradiction, still tracked
as m68-4:

- m68-4 (MINOR): the summary at `docs/rfc/0068-hosted-heap-allocator-abi-and-executable-verification.md:292-300`
  and this tracker's Round 4 bullet at `:140-143` accepted `STB_GLOBAL`
  (`1`) and `STB_WEAK` (`2`) and then described the excluded bindings as
  every binding other than `STB_WEAK`, a phrase that literally includes
  `STB_GLOBAL` and contradicts the accepted set. The implemented rule at
  `compiler/artifact/publication/executable-inspector.cc:381`
  (`binding == 1 || binding == 2`) and `:391` (`if (!globalOrWeak) continue`)
  accepts exactly global and weak bindings and skips every other binding,
  including `STB_LOCAL` (`0`).

### Round 5 revision (2026-12-23)

- m68-4: Removed the contradictory binding phrase from the RFC summary
  (now `docs/rfc/0068-...md:292-300`) and from this tracker. The unified
  rule states that eligible ELF records are exactly `STB_GLOBAL` (`1`) and
  `STB_WEAK` (`2`), and every other binding including `STB_LOCAL` (`0`) is
  excluded from undefined-reference rejection and required-definition
  counting. The technical ELF detail at `:312-324` already stated the same
  rule and is unchanged; the Mach-O non-STAB `N_EXT` filtering and the single
  `LC_SYMTAB`/`MalformedImage` clause at `:325-339` are unchanged; the
  Security wording at `:403-407` already refers to eligible undefined runtime
  reference records. The Status History records the Round 5 row.

Status remains `REVIEW` with `approvers: []` and `decision: TBD`. The Round 4
re-review returned REQUEST-CHANGES with the single residual m68-4 item; the
Round 5 revision closes it and independent Round 5 owner review is pending.

### Round 5 independent re-review returned changes (2026-12-24)

An independent read-only owner re-review of frozen Round 5 commit
`b2564d322f3ca12142878bb5fc0c36f951ad01fb` approved four of the five required
owners and returned changes only from `spec-audit` on the residual `m68-4`
wording item:

- runtime-memory: APPROVE.
- concurrency: APPROVE.
- ir-backend: APPROVE.
- verification: APPROVE.
- spec-audit: REQUEST-CHANGES due to m68-4.
- m68-4 (MINOR): the Round 5 revision still left the excluded binding phrase
  in five locations of `docs/rfc/**` (`docs/rfc/0068-hosted-heap-allocator-abi-and-executable-verification.md:584`,
  the Round 5 Status History row, and this tracker at `:165`, `:175`, `:184`,
  and `:213`), including a tracker statement claiming a repository scan
  returned no matches. The claim was false while those literal occurrences
  remained, so the review returned the RFC until the phrase was fully removed
  and a fresh scan confirmed zero matches.

### Round 6 revision (2026-12-24)

- m68-4: Removed every remaining literal occurrence of the excluded binding
  phrase from the RFC Status History row and from this tracker's historical
  Round 4 record, Round 5 record, and Review Tracker evidence notes, replacing
  each with precise wording that accepts exactly `STB_GLOBAL` (`1`) and
  `STB_WEAK` (`2`) and excludes every other binding including `STB_LOCAL`
  (`0`). The ELF and Mach-O technical rules at
  `docs/rfc/0068-hosted-heap-allocator-abi-and-executable-verification.md:290-339`
  are unchanged. A repository scan on the frozen Round 6 commit confirms zero
  matches for the excluded phrase under `docs/rfc/`. The Status History records
  the Round 6 row.

Status remained `REVIEW` with `approvers: []` and `decision: TBD` after the
Round 6 revision. The Round 5 re-review approved four required owners and
returned only `m68-4`; the Round 6 revision closed it.

### Round 14 final independent re-review approved (2026-12-24)

Frozen Round 6 commit `9f72f6cf9013a127b1f9fe6da4e94768589cc5b0` completed
the independent review of RFC 0068: `runtime-memory`, `concurrency`,
`ir-backend`, `spec-audit`, and `verification` all returned APPROVE (5/5 GO),
closing the residual m68-4 wording finding. RFC 0068 and this tracker remained
byte-identical through Rounds 7-14 while RFC 0069 was revised. On 2026-12-24
the Round 14 independent read-only final review of frozen commit
`472be616a3112b4355ea212e6e3a97447b5e01d1` confirmed RFC 0068 remains
byte-identical to `9f72f6cf` and returned 5/5 APPROVE for RFC 0068; combined
with RFC 0069's 7/7 APPROVE (with `m69-6` closed), the final Round 14 result
is 12/12 APPROVE (GO). RFC 0068 advanced from `REVIEW` to `ACCEPTED` on
2026-12-24; the frontmatter `approvers` lists all five required owners and
`decision` points to this tracker's Decision Record.

| Proposal SHA-256 | `ccef3e1779a05274df2a41f361d71426c90de65d2ef723b61e8a96a06a7dc23f` |
|---|---|

## Review Tracker

Status: ACCEPTED (2026-12-24). Round 1 was a consolidated review that returned
REQUEST-CHANGES; no per-owner verdict was recorded individually in that pass.
Round 2 was a consolidated independent review that returned REQUEST-CHANGES
(NO-GO) with the findings recorded above; no per-owner verdict was recorded
individually in that pass either. Round 3 recorded per-owner verdicts:
`runtime-memory`, `concurrency`, and `verification` APPROVE, while
`ir-backend` and `spec-audit` returned changes due to m68-4. The Round 4
independent re-review of frozen `a6c5162e` was consolidated and returned
REQUEST-CHANGES with the single residual m68-4 contradiction recorded above;
no separate per-owner Round 4 verdict was emitted in that pass. The Round 5
revision closed that item in the summary and technical rules but left the
excluded binding phrase in the Status History row and tracker records; the
Round 5 independent re-review of frozen `b2564d32` approved `runtime-memory`,
`concurrency`, `ir-backend`, and `verification`, and returned `spec-audit` on
m68-4. The Round 6 revision removed every remaining literal occurrence, and
the Round 6 review of frozen `9f72f6cf` approved all five required owners
(5/5 APPROVE, GO). The Round 14 independent read-only final review of frozen
`472be616` reconfirmed 5/5 APPROVE on 2026-12-24 and advanced RFC 0068 to
`ACCEPTED`.

| Owner | Round 1 verdict | Round 2 verdict | Round 3 verdict | Round 4 re-review verdict | Round 5 verdict | Round 5 re-review verdict | Round 6 verdict | Round 14 final verdict | Evidence / notes |
|---|---|---|---|---|---|---|---|---|---|
| runtime-memory | PENDING | REQUEST-CHANGES (consolidated) | APPROVE | REQUEST-CHANGES (consolidated, m68-4 wording only) | PENDING | APPROVE | APPROVE | APPROVE | Round 3, Round 5 re-review, and Round 6 approved; the residual item was symbol-binding wording with no allocator ABI or raw-task semantic change; Round 14 final re-review APPROVE (5/5 GO). |
| concurrency | PENDING | REQUEST-CHANGES (consolidated) | APPROVE | REQUEST-CHANGES (consolidated, m68-4 wording only) | PENDING | APPROVE | APPROVE | APPROVE | Round 3, Round 5 re-review, and Round 6 approved; the binding wording fix does not change raw-clone or allocator concurrency semantics; Round 14 final re-review APPROVE (5/5 GO). |
| ir-backend | PENDING | REQUEST-CHANGES (consolidated) | REQUEST-CHANGES (m68-4) | REQUEST-CHANGES (consolidated, residual m68-4 contradiction) | PENDING | APPROVE | APPROVE | APPROVE | Round 3 returned due to m68-4; Round 5 unified the rule with `executable-inspector.cc:381,391` (accept GLOBAL/WEAK only, exclude LOCAL and all other bindings); Round 6 removed the leftover literal phrase and approved; Round 14 final re-review APPROVE (5/5 GO). |
| spec-audit | PENDING | REQUEST-CHANGES (consolidated) | REQUEST-CHANGES (m68-4) | REQUEST-CHANGES (consolidated, residual m68-4 contradiction) | PENDING | REQUEST-CHANGES (m68-4) | APPROVE | APPROVE | Round 3 and Round 5 re-review returned due to m68-4; Round 6 removed every remaining literal occurrence of the excluded binding phrase from the RFC and tracker and confirmed zero scan matches, then the Round 6 review approved; Round 14 final re-review APPROVE (5/5 GO). |
| verification | PENDING | REQUEST-CHANGES (consolidated) | APPROVE | REQUEST-CHANGES (consolidated, m68-4 wording only) | PENDING | APPROVE | APPROVE | APPROVE | Round 3, Round 5 re-review, and Round 6 approved; wording verified against `executable-inspector.cc:107, :381, :577, :624`; Round 14 final re-review APPROVE (5/5 GO). |

## Decision Record

Accepted on 2026-12-24. The Round 6 review of frozen commit
`9f72f6cf9013a127b1f9fe6da4e94768589cc5b0` approved all five required owners
(`runtime-memory`, `concurrency`, `ir-backend`, `spec-audit`, `verification`;
5/5 APPROVE, GO) after the Round 6 revision closed the residual m68-4 wording
item, and RFC 0068 plus this tracker remained byte-identical through Round 14.
The Round 14 independent read-only final review of frozen commit
`472be616a3112b4355ea212e6e3a97447b5e01d1` confirmed RFC 0068 remains
byte-identical with 5/5 APPROVE; combined with RFC 0069's 7/7 APPROVE, the
final result is 12/12 APPROVE (GO). RFC 0068 advanced from `REVIEW` to
`ACCEPTED` with `approvers` covering all five required owners and `decision`
pointing to this record; the allocator ABI, link plan, and inspector contract
are unchanged.

## Implementation Tracker

- Phase G1 implementation is merged in PR #100 on 2026-12-23: the runtime
  archive exposes the four `__zom_heap_*` C11 entries; the LIR structural
  verifier authenticates the closed runtime domain and allocator signatures;
  the LLVM translator reports required runtime symbols after optimization; the
  hosted link plan projects ELF/Mach-O symbol spellings; the executable
  inspector proves unique executable file-backed definitions; and the runtime,
  C ABI, LIR, LLVM, publication, and linker tests are in place.
- PR #102 is merged on 2026-12-23 and supplies the object/union drop cleanup
  baseline tracked primarily by RFC 0069; it does not change the allocator ABI
  or the executable inspection contract of this RFC.
- Future source touch must synchronize the stale raw-task comments at
  `runtime/alloc.h:30` ("which has no TLS") and
  `tests/unittests/runtime/CMakeLists.txt:29` ("a no-TLS clone child") to the
  missing-independent-hosted-thread-state wording (clone without
  `CLONE_SETTLS` shares the creator's TLS pointer). This docs branch does not
  modify source; the synchronization belongs to the later source change that
  touches those files.
- The present review revision changes only `docs/rfc/**`; no source code is
  modified. The RFC remains in REVIEW pending independent Round 6 owner review.
  The Round 6 change is a single docs-only commit on top of frozen
  `b2564d322f3ca12142878bb5fc0c36f951ad01fb` and removes the remaining literal
  occurrences of the excluded binding phrase without changing any
  implementation contract.
- The acceptance change on 2026-12-24 updates only `docs/rfc/**` (this RFC's
  frontmatter and Status History, this tracker, and the RFC index); no source
  code or implementation contract is modified.
