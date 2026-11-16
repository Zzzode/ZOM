
## Round-3 Re-Review (2026-11-14, after targeted fixes)

| Owner | Verdict | Closure |
|---|---|---|
| concurrency | APPROVE after fixes | futex bitset ABI, two directed words, allocator alignment/OOM, Vyukov predicates, drain-before-closed, after(0)+else all RESOLVED. R3 additions applied: C1 waiter claim completion now has ack-before-free protocol + per-node completion word (registered->claimed->unlinked->freed); C2 Treiber ABA now uses packed 128-bit DWCAS (lock cmpxchg16b), not separate ptr+usize; C3 futex attribution corrected (entries defined in 0063, only ExternCall terminator from 0060). |
| verification | APPROVE | channel_reject_neg_07 named; ZOM4152 split (4169); concrete soak N=1024/W=4/R=100/TIMEOUT 600; objdump -d; reservations workflow. No new findings. |
| spec-audit / ir-backend / binder-checker / lexer-parser / runtime-memory | APPROVE (R2) | MemoryOrdering, atomic IR home, conditional markers, token syntax all held. |
