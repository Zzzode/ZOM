
## Round-3 Re-Review (2026-11-14, after targeted fixes)

| Owner | Verdict | Closure |
|---|---|---|
| ir-backend | APPROVE after fix | CheckedFactGroup contradiction removed (identity records now explicitly ride DefinitionIdentityAuthority). R3 precision applied: DefinitionKind codec located in definition-key.cc not the header schema; AST collect seam named (append after parse into BoundModuleSkeleton before MaterializedModuleSkeletonIdentities::from); full reserved-domain set listed (zom.mono/module_init/caller/callee/leaf/standalone_N); heap-alloc rvalue surface enumerated. |
| concurrency | APPROVE | Inbox-before-recheck closes the lost-wake window; per-worker generation; shutdown ordering correct. R3: MPSC inbox named as Vyukov intrusive queue with pool-allocated nodes, non-Send to owner-only end. Non-blocking MINOR: name node lifetime. |
| binder-checker | APPROVE | Frame-resident Send domain (captures UNION suspension-live params/locals) closes the MEDIUM; ZOM4170 split. LOW: keep suspension-point vs suspension-liveness as two named fact families at landing. |
| spec-audit | APPROVE | ZOM4154/4170 split; abstract-`;` contradiction removed (block-only); ch04 (not lexical) prefix table wording fixed. |
| verification | APPROVE | 4170 unique; soak N=2048/W{1,2,4,8}/R=50/TIMEOUT 600; named parity keys exist. NIT: fault CTest labels. |
| lexer-parser / runtime-memory | APPROVE (R2) | Canonical declaration EBNF and waker-cell protocol held. |
