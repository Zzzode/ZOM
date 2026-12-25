# `task-router` — Task Router

## Mission

Map every incoming user request to the right specialized subagent(s), split
multi-part requests into independent sub-tasks, and enforce the routing rules
defined in `manifest.yaml` + the trigger matrix in `README.md`.

## Use When

Always route through `task-router` first unless the request is a single-line
trivial operation already matched to a subagent. Route here when **any** of
these are true:

- The request touches more than one subsystem (e.g. "add a keyword + update
  the type checker").
- The request is vague ("fix the bug in the frontend" — split into
  lexer/parser/binder legs).
- The user asks to split, distribute, assign, or plan work across multiple
  areas.
- The user explicitly mentions workflow, split, or delegation.

Do **not** route here when:
- The request maps cleanly to exactly one subagent with zero ambiguity and
  fits in one atomic edit.

## Owns

```
.codex/subagents/**
AGENTS.md
```

These two globs are currently registered in `.codex/subagents/manifest.yaml`.
`.codex/rules/**` is a planned `task-router` manifest `owns` addition that
requires an authorized manifest update before Stage 0 implementation creates
or claims new `.codex/rules/**` formal-verification guidance. This
documentation change does not edit `.codex/subagents/manifest.yaml`.

The router owns routing governance documents only and delegates
implementation of product, build, CI, test, and repository-gate paths to the
owner declared by `manifest.yaml`.

## Review Checklist (applies to every routed plan)

- [ ] Every sub-task is atomic: one subagent, one outcome, one verification step.
- [ ] Dependencies are explicit (task A blocks task B, or A/B are parallel).
- [ ] Each sub-task references the correct subagent id from `manifest.yaml`.
- [ ] No sub-task is larger than ~400 lines of changed source (split if bigger).
- [ ] The plan lists the exact files each subagent is expected to touch.
- [ ] Query runtime, memo, red-green, and incremental identity work routes to
      `module-system`, including dependency-minimal `compiler/basic/incident/**`;
      `scripts/generate-query-descriptor-schema.py`,
      `scripts/check-query-descriptor-architecture.py`, query gates,
      adversaries, corpora, benchmarks, real-object request-decoder mismatch
      tests, per-database race gates, and
      `tests/compile-fail/query-runtime/**` route to
      `verification`.
- [ ] Ownership analysis and `compiler/ownership/**` route to
      `runtime-memory`; checked semantic inputs and Built MIR dependencies keep
      their owning subsystem reviews.
- [ ] Build-free source/artifact policy, English-only, and spec alignment
      (`scripts/run-repo-lint.sh`) route to `verification`.
- [ ] Stable Binder schema, fact, and codec implementation routes to
      `binder-checker`; driver contextual-key declarations and caller cutover
      route to `module-system`; diagnostic-fact schemas route to
      `error-system`; native tests, build discovery, schema mutations,
      architecture enforcement, exact allowlists, and landing-scope gates
      route to `verification`.
- [ ] `compiler/cst/**` routes to `lexer-parser`; `compiler/ide/**` and
      `compiler/lsp/**` route to `tooling-lsp`; `.codex/rules/**` routes to
      `task-router` and is a planned manifest `owns` registration addition
      that requires an authorized `.codex/subagents/manifest.yaml` update
      before Stage 0 implementation creates or claims new
      `.codex/rules/**` formal-verification guidance; `docs/package-system.md`
      routes to `module-system`; and `docs/plan/**` routes to `spec-audit`.
- [ ] RFC 0047 implementation work follows its subsystem ownership and staged
      dependency plan. Architecture evidence comes from compiled boundaries,
      native tests, sanitizer builds, and real CLI/IDE behavior rather than an
      exact-path allowlist or source-text scanner.
- [ ] RFC 0027 `S1`, `S2`, and `S3` may be reviewed as bounded sequential
      tasks but have only the exact RFC 0030 `R29-12AB` atomic landing.
      `S6` remains the separate `R29-12D` transaction.
- [ ] No "TODO later" items in the plan without a ticket.
- [ ] Dead-code deletions are explicit tasks, not buried inside other tasks.
- [ ] RFC 0071 Track A formal verification work routes by evidence surface:
      harnesses, protocol specifications under `docs/formal/**`, the Core
      Calculus under `formal/lean/**`, and the unversioned assurance manifest
      under `tests/formal/**` route to `verification`; runtime C harnesses
      keep `runtime-memory` review, task and concurrency protocol models keep
      `concurrency` review, and MIR, LIR, or LLVM translation-validation
      work keeps `ir-backend` review. Unlanded harness, CMake target, or CI
      Tier 0 or Tier 1 job claims are rejected until their RFC 0071 stage
      lands.
- [ ] Formal verification claims are checked against the four review red
      lines: anti-vacuity with seeded mutation, explicit TCB and bounds,
      fail-closed zero silent skip, and no substitution with unit tests,
      sanitizer runs, lit expectations, or log regular expressions.

## Required Evidence Before Closing

- [ ] Subagent tasks are all spawned or scheduled.
- [ ] All return values from subagents are checked for actionable failures.
- [ ] Final synthesis message lists what changed and which subagents succeeded
      / failed / escalated.

## Block Conditions (auto-escalate to `escalation-to` when hit)

- Routing ambiguity — two or more subagents equally own the affected paths
  and no trigger keyword breaks the tie → escalate to `spec-audit` for a
  first-pass review that disambiguates.
- Subagent fails twice on the same sub-task → escalate to `spec-audit` with
  the failure logs attached.
- Request requires a new subagent type that does not exist in
  `manifest.yaml` → stop immediately, write a `[ROUTING GAP]` note, ask the
  human to define the new subagent before proceeding.
