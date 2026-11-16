
## Round-3 Re-Review (2026-11-14, after pump-model rework and fixes)

| Owner | Verdict | Closure |
|---|---|---|
| concurrency | APPROVE after fix | S1 pump mask BLOCKER fixed: pump now ALSO blocks the set and rt_sigtimedwait dequeues blocked-pending signals (sigwait contract, zc/async-unix.cc precedent), no default-TERM window; mask held during handler. S2 stale rt_sigaction/trampoline/altstack text removed from Summary/Goals/Alternatives. S3 coalesce made an external test metric (pump cannot count kernel-side coalescing). EINTR/morphing and leader-self-pump clarified. |
| runtime-memory | APPROVE after fix | Same mask-direction fix; freestanding entries (__zom_signal_register/mask/pump_wait, syscalls 14/128) verified; InterruptContext specified as trivial ZST token with no-escape checker rule; no Linux trampoline/altstack gap. |
| lexer-parser | APPROVE after fix | EBNF corrected to `TypeParameters? FunctionSignature BlockStatement` (no duplicated parameter clause; generic now parseable so ZOM4162 stays reachable); ch17 added to impact; recovery touch points retained. |
| ir-backend | APPROVE after fix | Three Summary/Goals stale references removed; zero LIR CC change confirmed; only the unimplemented bare-metal iretq keeps a trampoline; no dead Linux IR/asm node. |
| spec-audit | APPROVE | Four-code split (4166/4171/4167/4172); EBNF no longer bakes `-> Unit`; pump honesty; tgkill given unique ZOM4173. |
| verification | APPROVE after fix | tgkill row now unique ZOM4173 (no "family" reuse); R=200/cap-64/TIMEOUT 300; privileged lane labels; coalesce as external assertion. |
