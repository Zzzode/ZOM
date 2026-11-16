# RFC 0061 Review And Implementation Tracker

## Discussion Record

RFC 0061 is the informational end-state architecture and ordered roadmap for the
concurrency pillar. It classifies every construct, pins the dependency graph
0062 -> 0063 -> 0064 -> 0065, and states the cross-cutting safety thesis. The
subordinate RFCs 0062-0065 are already ACCEPTED, so this review checks that 0061
accurately reflects their final decisions rather than an earlier draft, and that
an informational RFC stays free of unimplementable or contradictory guidance.

Key reconciliations already applied: the `MemoryOrdering` naming and location,
the signal-pump model with a standard-ABI handler and no Linux trampoline, and
the resolved Open Questions pointing at the owning RFCs.

## Review Tracker

Status: REVIEW. One agent review per required owner.

| Owner | Surface reviewed | Verdict | Date | Evidence / findings |
|---|---|---|---|---|
| concurrency | layer map, dependency order, protocol coherence | APPROVE | 2026-11-15 | Dependency graph matches all four sub-RFC frontmatter `requires` chains edge by edge; MemoryOrdering path, scope/select keyword classification, channel::new syntax, signal-pump model (rt_sigtimedwait 128, standard-ABI handler, no Linux trampoline), handler restrictions, raw-pointer double-negative marker all verified consistent; no unimplementable or contradictory protocol claims. NIT (non-blocking): (1) "physical and async tasks share the same Task<T> handle" (0061 ~:243) is stronger than RFC 0064 ever promises - 0064 never names Task<T> and spawn-blocking returns a completion future; reword to "share a join-handle interface shape" or add an explicit alias commitment to 0064; (2) note in Status History that 0062-0065 are ACCEPTED while the foundation 0060/0061 are still in REVIEW, making this review the pillar-wide gate. |
| binder-checker | marker/scheduler conceptual accuracy | APPROVE | 2026-11-15 | All marker/scheduler concepts verified consistent with ACCEPTED 0062-0065 and real source: Send/Sync terminology only (Sendable appears solely in Swift prior art), no SuspendSafe residue, Copy/Linear sealed authority accurate, negative-first explicit fact precedence matches marker-proof.cc, M:N scheduler and interrupt restrictions match 0064/0065, AST-vs-reserved-token split accurate. NIT (non-blocking): (1) "share the same Task<T> handle" (~:243) is not confirmed by RFC 0064, which models a Waker/fat notification unit (~0064:166) and never names Task<T> - add a cross-reference or the unification point to prevent forking; (2) conditional marker impls, RFC 0062's core mechanism for Sync containers, are never mentioned in the final-marker-semantics charter (~:204-210); the existing "RFC 0062 owns the exact derivation tables" sentence covers it, precision only. |
| ir-backend | IR construct classification accuracy | APPROVE | 2026-11-15 | Every IR classification cross-checked against real source and ACCEPTED sub-RFCs: ExternCall ownership (0x0c free, TerminatorKind max 0x0b), atomic library types vs LIR nodes, async state machine reusing structural CFG verification, interrupt no-CC-field (lir::Function has none), reserved-token vs AST-node split, and the acyclic dependency order all match; no substantive drift. NIT (non-blocking): (1) detached/blocking/priority labeled "existing tokens" (~:175) - they are contextual identifier productions, not lexer tokens; (2) 0061 never names ExternCall although 0063 hardcodes the node and its 0x0c tag - add an explicit cross-reference to the 0060 ExternCall contract in the layer map or Non-Goals. |
| runtime-memory | freestanding/ownership framing | APPROVE | 2026-11-15 | Informational RFC with no code or memory contract of its own; freestanding/ownership framing consistent with ACCEPTED downstream RFCs: requires chains match all frontmatter, pump model and no shared altstack match 0065, allocator-to-0063 and physical-pool reuse match 0064, safety thesis fully delegated to markers plus 0063 synchronization types with no contradiction. NIT (non-blocking): (1) same Task<T> shared-handle wording (~:242) - soften to "same join-once handle shape" or add the type-naming commitment downstream; (2) Repository Impact (~:292) assigns the whole runtime/** to runtime-memory, conflicting with the subagent manifest exclusion glob (!runtime/**/task*|async*|actor*|channel*|scheduler*) and the 0060/0063 tables that assign runtime/task, runtime/syscall, allocator and futex entries to concurrency - rewrite the row per the manifest glob since the RFC's own AC requires no construct to have two owners. |
| spec-audit | terminology consistency, no drift, OQ honesty | APPROVE | 2026-11-15 (re-review) | Round 1 REQUEST-CHANGES; all three MAJOR and the NIT verified FIXED in focused re-review: for-in now has required parens (g4:1417); detached/blocking/priority/until reworded as contextual identifier productions with no lexer token (ZomLexer.g4 has no such tokens; g4:79-104,1451 IDENTIFIER predicates); priority marked deferred with "unassigned follow-up" owner and the advisory claim dropped (RFC 0064 has zero "priority" hits); "marker interface" wording in place. Folded peer NITs also verified: Task<T> handle softened to join-once interface shape, ExternCall 0x0c cross-reference row added and accurate, runtime/** impact split matches manifest globs character-for-character, Status History gate note present, conditional marker impls and ZOM2101 factually stated (diagnostics-parse.def:120, declaration-parser.cc:2480). ASCII clean; check-rfc zero violations for 0061; all example syntax cross-checked against the grammars. No new findings. |
| verification | roadmap testability, no unmeasurable claims | APPROVE | 2026-11-15 | Informational RFC correctly delegates all freestanding/privileged harness to sub-RFCs; only check-rfc/README/cross-ref evidence, all real; no invented or unmeasurable test mechanism; the one judgment AC (graph feasible) is appropriate for an owner decision. |

## Decision Record

ACCEPTED on 2026-11-15. All six required owners recorded genuine agent-review
approvals: concurrency, binder-checker, ir-backend, runtime-memory, and
verification approved in round 1 with non-blocking NITs only; spec-audit
returned REQUEST-CHANGES in round 1 and approved the focused re-review after
its three MAJOR findings and one NIT were fixed. Every NIT from the approving
owners was folded into the accepted text: join-once handle interface shape,
conditional marker impl and ZOM2101 wording, contextual identifier
classification, ExternCall cross-reference, manifest-aligned runtime ownership
rows, and the pillar-gate Status History note. `python3 scripts/check-rfc.py`
reports no violation for RFC 0061, and the document is pure ASCII.
