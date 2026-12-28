# RFC 0071 Track A Layer 1 Stage 1a-0, Stage 1a-1, and Stage 1a-2 CBMC Proof Bundles

This directory contains the bounded CBMC proof bundles for the RFC 0071 Stage
1a-0, Stage 1a-1, and Stage 1a-2 runtime surface. Each bundle is a real two-pass CBMC run
over the production runtime source, with explicit trusted computing base (TCB)
models under `stubs/`, independent mutation patches under `mutations/`, and a
machine-checked contract in `tests/formal/assurance-manifest.json`.

## Scope

Modeled runtime components:

- `runtime/freestanding-alloc.c`: zero-size sentinel handling, 16-byte block
  alignment and 4 KiB page alignment, size-class arithmetic and bounds, block
  and page rounding overflow guards, the Treiber free-list push and pop with
  monotonic ABA tag and the sequential 128-bit compare-and-exchange model,
  refill chunk carving, the Linux futex refill lock including contended wait
  and wake, double-checked pop under the lock, large allocation mapping and
  unmapping routing, and the out-of-memory, size-overflow, invalid-free, and
  munmap-failure aborts.
- `runtime/refcount.h`: reference count initialization, retain, release,
  underflow, and destroy/free handoff.
- `runtime/panic.c`: panic record formatting, limits, escaping, write loop,
  signal mask, coverage flush, and exit status.
- `runtime/alloc.c`: host allocator validation, zero-size sentinels, zeroed
  allocation, realloc, deallocation, layout validation, overflow, and out of
  memory paths.
- `runtime/entry.c` and `runtime/process.c`: argc/argv/envp forwarding, exit
  status forwarding, and coverage flush ordering.
- `runtime/task/task-linux.c` and `runtime/task/task.h` with the
  `trampoline-linux.S` C ABI contract: spawn mapping, protection, and clone
  decision table with failure cleanup; raw-task lock list registration and the
  raw-thread predicate; managed allocation rejection diagnostic and exit;
  futex join wait retries with fatal futex and munmap failure aborts; the
  result read before munmap unmap-poison guard; and the exact
  `TaskControlBlock` and `TaskStartFrame` layout, alignment, and clone flag
  contract.
- `runtime/task/task-darwin.c`: hosted task spawn and join failure cleanup for
  malloc, pthread attribute initialization and stack size configuration, and
  pthread creation; pthread join failure abort; the result read before free
  poison guard; and the abort diagnostic EINTR retry and partial write loop.

Deferred components are recorded in the manifest under `deferred_components`:
the unimplemented RFC 0063 and RFC 0064 primitives, Layer 2 GenMC weak-memory
checking, Layer 3 Alive2 and differential verification, Layer 5 Lean proofs,
and the live implementation trace gate. The Stage 1a-2 task runtime bundles
model the C runtime units and the trampoline ABI contract; the trampoline
assembly instruction path and Darwin libSystem pthread internals are declared
TCB entries.

## Provenance and Tools

The proof tool is the official CBMC 6.11.0 release archive. The manifest pins
the SHA-256 digest of each official Linux package:

- `ubuntu-24.04-cbmc-6.11.0-Linux.deb`:
  `b3721aa541038384d7801ea3aeabbcddc3e8845ac8f1cbff637cf8dec7481ac8`
- `ubuntu-22.04-cbmc-6.11.0-Linux.deb`:
  `de9fa1cc4cf51c493e708a1c7608b192ad4956717b684d9c4501e22fd22d88a0`

Download and extract outside the repository, for example under
`~/.cache/zom-formal/cbmc/`. Never place downloaded archives or extracted
binaries inside the repository. CI downloads the ubuntu-24.04 package,
verifies the pinned digest with `sha256sum -c`, extracts it with
`dpkg-deb -x`, and passes the resulting `usr/bin/cbmc` path through
`CBMC_BIN`. On hosts whose glibc is older than the ubuntu-24.04 package
requires, the ubuntu-22.04 package is the local fallback.

The runner fails closed with exit code 2 when `CBMC_BIN` is missing, is not
executable, does not report CBMC 6.11.0, or its `--help` output does not
document the required safety, unwind, and `--cover` options.

## Runtime Seams

Production behavior is unchanged outside `ZOM_FORMAL_CBMC`. The only seams
are narrow preprocessor branches:

- `runtime/syscall/syscall.h`: route `zomSyscall6` to
  `__zom_cbmc_syscall6`, provided by the syscall stub, because CBMC cannot
  model the inline assembly syscall ABI.
- `runtime/panic.c`: use `SIZE_MAX` instead of `(size_t)-1` for the unbounded
  file input sentinel, and copy valid UTF-8 scalar bytes through a union so
  CBMC's conversion check does not reject the exact byte bit pattern.
- `runtime/entry.c`: bind `zomModuleInit` as a plain symbol so the stub can
  provide its body instead of the platform assembly symbol alias.
- `runtime/freestanding-alloc.c`: provide a sequential-consistency CBMC model
  of `zomCompareExchangeHead` that compares and updates the pointer and tag as
  one atomic unit, because CBMC cannot parse the inline assembly
  `lock cmpxchg16b` or `ldaxp`/`stlxp`; bound the refill carve size through
  `ZOM_FORMAL_CBMC_CHUNK_BYTES` so the carving loop stays within the manifest
  unwinding limit; and express the canonical zero-size sentinel as
  `UINTPTR_MAX - 15`, the identical 16-byte-aligned bit pattern, so the CBMC
  conversion check accepts the constant. Because the reduced 128-byte chunk
  is smaller than class sizes 144 through 4096, `blockCount` is zero for those
  classes and the returned chunk is not carved; the size 4096 boundary harness
  therefore verifies class routing and 16-byte alignment on the returned
  chunk, while production 64 KiB carve multiplicity and larger carve depths
  remain declared TCB. Non-CBMC builds keep the 64 KiB chunk and the header
  sentinel definition unchanged.
- `runtime/task/task-linux.c`: skip the inline `pause` and `yield` assembly in
  `rawTaskLockAcquire` under `ZOM_FORMAL_CBMC` only; bound the task mapping and
  guard sizes through `ZOM_FORMAL_CBMC_TASK_MAPPING_SIZE=256` and
  `ZOM_FORMAL_CBMC_TASK_GUARD_SIZE=64` so CBMC stays lightweight while keeping
  `kTaskMappingSize > kGuardSize`, 16-byte alignment, and every static
  assertion unchanged; and leave all production values and the raw syscall
  path unchanged outside `ZOM_FORMAL_CBMC`.
- `runtime/task/task-darwin.c`: insert only a `#ifdef ZOM_FORMAL_CBMC` seam
  after the production includes that declares the bounded Darwin TCB stub
  prototypes and redirects `malloc`, `free`, `pthread_attr_init`,
  `pthread_attr_setstacksize`, `pthread_attr_destroy`, `pthread_create`,
  `pthread_join`, `write`, and `_Exit` to those stubs; production includes and
  production code are unchanged outside `ZOM_FORMAL_CBMC`. This lets CBMC on
  Linux model the Darwin task unit without libSystem thread scheduling.

No `<stdatomic.h>` dependency is introduced. All stubs live under
`tests/formal/cbmc/stubs/`. The syscall stub has an explicit fail-closed
unknown syscall path that executes `__CPROVER_assert(0, ...)` followed by
`__CPROVER_assume(0)`. The freestanding allocator uses
`freestanding_alloc_stub.c`, an explicit decision table for `write`,
`exit_group`, `mmap`, `munmap`, and `futex`; `write` returns the full bounded
length once with no `EINTR`, short-write, or error modeling; `exit_group`
requires status 70 and an expected diagnostic matching the write payload;
`mmap` serves a bounded two-slot pool of 128-byte chunks and 8192-byte or
12288-byte page mappings, honors the failure toggle, and returns failure for
lengths above 12288 when the large-failure toggle is enabled; `munmap`
matches a live bounded mapping exactly and honors its failure toggle; and
`futex` wait models a peer unlock (plus an optional peer free-list push) only
for the contended lock word while returning `EAGAIN` for a mismatched word.
The hardware 128-bit CAS instruction equivalence, the reduced chunk bound, the
sentinel expression seam, the syscall and failure injection semantics, and the
futex progress model are recorded as explicit manifest TCB entries. The Stage
1a-2 task stubs are `task_linux_stub.c` and `task_darwin_stub.c`. The Linux
stub is an explicit decision table for `write`, `mmap`, `mprotect`, `munmap`,
`gettid`, `futex`, and `exit_group`; it serves a single bounded mapping storage
object whose base sits at a 16-byte object offset so pointer-to-integer casts
have a nonzero object offset (CBMC 6.11 simplifies signed comparisons of
offset-zero pointer casts incorrectly), validates the bounded mapping and guard
split, poisons the last 64 bytes covering the start frame and task control block
on a successful `munmap`, models futex EAGAIN and EINTR retries plus one child
wake that publishes the result and clears the child TID, validates the clone
flag set and start-frame layout in `zomCloneTask`, and supports normal, EINTR
retry, partial-write, and failure diagnostic scripts with byte-exact message
matching at `exit_group`. The Darwin stub models a single 32-byte task control
block slot in a 64-byte aligned object, poisons the slot on `free`, models the
pthread attribute, stack size, thread creation, and join boundaries with
failure toggles, records the start routine and context for deterministic
`runTask` execution, and models the diagnostic write script and exit status.
The `trampoline-linux.S` assembly instruction path, the `mfence` and
`dmb ish` release barriers, and the Darwin libSystem pthread internals are
recorded as explicit manifest TCB entries.

## Two-Pass Protocol

For every manifest entry the runner executes:

1. Pass 1: full safety checks selected by the manifest, the manifest unwind
   bounds, and `--unwinding-assertions`. This pass never uses `--cover`. It
   must exit zero and report `VERIFICATION SUCCESSFUL` with no `FAILURE`.
2. Pass 2: the identical translation unit, defines, and unwind bounds with
   `-DZOM_CBMC_COVER_PASS=1 --cover cover --json-ui`. The runner parses the
   JSON goals and requires every manifest cover identifier to be
   `satisfied`, with no missing or unexpected cover goals.

`ZOM_COVER` expands to `__CPROVER_cover` only in Pass 2 because
`__CPROVER_cover` is recognized only in cover mode.

Each harness also has an independent mutation patch. The runner copies the
repository runtime and harness tree into a temporary directory, applies the
patch there, runs the mutation entry with Pass 1 checks, and requires a
nonzero exit with `VERIFICATION FAILED`. A mutation that compiles to
`VERIFICATION SUCCESSFUL` or fails for an unrelated reason is reported as a
runner failure. Repository files are never patched in place.

## Harnesses

| Harness | Component | Entries | Main properties |
| --- | --- | --- | --- |
| `cbmc-refcount` | `runtime/refcount.h` | `cbmc_harness` | Init zero abort, nonzero init, retain normal, UINT64_MAX abort, zero retain abort, nonfinal and final release, underflow abort, destroy and free once |
| `cbmc-panic-format` | `runtime/panic.c` | `cbmc_harness` | Null info and message, out-of-range kind, 1024-byte file cap, 4096-byte detail input cap, 7104-byte detail output cap, CR/LF expansion, malformed UTF-8, 10-digit line and column, trailing newline, total record at most 8192 bytes |
| `cbmc-panic-abort` | `runtime/panic.c` | `cbmc_harness` | Lock acquire, write length and retry handling, SIGPROCMASK, coverage flush before exit for hosted threads, raw-thread flush suppression, exit status 101 |
| `cbmc-host-alloc` | `runtime/alloc.c` | 26 bounded scenario functions selected by `ZOM_CBMC_CASE` | Zero-size sentinel, allocation and zeroed allocation, realloc null/grow/shrink/zero, dealloc null and sentinel, raw-task rejection, bad magic/size/alignment/base, overflow, OOM |
| `cbmc-entry-process` | `runtime/entry.c`, `runtime/process.c` | `cbmc_harness` | argc/argv/envp forwarding, returned status forwarding, module init once, coverage flush before exit |
| `cbmc-freestanding-alloc-zero-size` | `runtime/freestanding-alloc.c` | `cbmc_fs_zero_size_sentinel` | Zero-size sentinel value and alignment, null and sentinel zero-size free symmetry, no mapping or abort |
| `cbmc-freestanding-alloc-small` | `runtime/freestanding-alloc.c` | `cbmc_fs_small_lifo_aba`, `cbmc_fs_class_arithmetic` | Carved block LIFO reuse, non-aliasing, monotonic ABA tag on push and pop, link integrity, symbolic size-class index 0 through 255, block and page rounding bounds |
| `cbmc-freestanding-alloc-refill` | `runtime/freestanding-alloc.c` | `cbmc_fs_refill_carving`, `cbmc_fs_refill_lock_contended`, `cbmc_fs_refill_lock_double_check_pop`, `cbmc_fs_refill_oom_abort` | Repeated refill carve, uncontended lock, contended futex wait and wake, peer-pushed double-checked pop without refill, refill mmap failure OOM abort |
| `cbmc-freestanding-alloc-limits` | `runtime/freestanding-alloc.c` | `cbmc_fs_alloc_overflow_modes`, `cbmc_fs_page_rounding` | Size overflow on `UINT64_MAX`, `UINT64_MAX - 8`, `INT64_MAX`, `INT64_MAX - 4094`, free with `UINT64_MAX` and `INT64_MAX`, page rounding guard overflow on `UINT64_MAX` and `UINT64_MAX - 8`, page boundary OOM, symbolic block and page rounding bounds |
| `cbmc-freestanding-alloc-free` | `runtime/freestanding-alloc.c` | `cbmc_fs_free_zero_size_modes`, `cbmc_fs_free_alignment_modes` | Null and sentinel zero-size free acceptance, zero-size and sentinel mismatches, null nonzero size, small unaligned and large non-page-aligned rejects, valid small aligned push |
| `cbmc-freestanding-alloc-large` | `runtime/freestanding-alloc.c` | `cbmc_fs_large_alloc_free`, `cbmc_fs_large_oom_abort`, `cbmc_fs_large_munmap_fail_abort` | Large mmap and munmap routing and rounded lengths, size 4096 boundary small class, large OOM abort, munmap failure abort |
| `cbmc-task-linux-spawn` | `runtime/task/task-linux.c` | `cbmc_task_spawn_mmap_fail`, `cbmc_task_spawn_mprotect_fail`, `cbmc_task_spawn_clone_fail`, `cbmc_task_spawn_success` | mmap failure abort, mprotect failure cleanup abort, clone failure cleanup abort, exact mmap and mprotect bounds, exact clone flags, child TID sentinel, start frame and TCB layout and alignment, returned handle |
| `cbmc-task-linux-raw-list` | `runtime/task/task-linux.c` | `cbmc_task_raw_lifecycle`, `cbmc_task_raw_list_integrity`, `cbmc_task_reject_raw_eintr`, `cbmc_task_reject_raw_partial` | Empty raw list fast path, raw task register and predicate and result and unregister lifecycle, three-node intrusive list head and non-head unregister integrity, rejection diagnostic EINTR retry and partial write with exit status 70 |
| `cbmc-task-linux-join` | `runtime/task/task-linux.c` | `cbmc_task_join_immediate`, `cbmc_task_join_contended_retry`, `cbmc_task_join_fatal_futex_error`, `cbmc_task_join_munmap_fail` | Immediate zero child TID join, contended futex EAGAIN and EINTR retry until child wake publishes result, fatal futex abort, munmap failure abort, unmap poisoning proving result read before unmap |
| `cbmc-task-darwin` | `runtime/task/task-darwin.c` | `cbmc_task_darwin_spawn_malloc_fail`, `cbmc_task_darwin_spawn_attr_init_fail`, `cbmc_task_darwin_spawn_stacksize_fail`, `cbmc_task_darwin_spawn_create_fail`, `cbmc_task_darwin_spawn_join_success`, `cbmc_task_darwin_join_fail` | malloc failure abort, attribute init failure free and abort, stack size failure destroy and free and abort, pthread create failure destroy and free and abort, 256 KiB stack and runTask publication and result read before free poison and exact return, pthread join failure EINTR and partial write abort |

The freestanding allocator harnesses use 10-bit object addressing because the
address-taken objects in the bounded mapping pool, harness buffers, and stubs
exceed the 8-bit object-ID budget, and all seven safety checks remain enabled.
Their paths are bounded by
the manifest unwindset: `zomFreestandingAllocAbort` two, `zomRefillClass`
eight, `zomRefillLock` four, `zomPopBlock` and `zomPushBlock` two, and the
bounded abort message comparison fifty-six iterations for the longest 55-byte
diagnostic.

The host allocator harness excludes `unsigned-overflow-check` because
`runtime/alloc.c` intentionally performs C unsigned modular arithmetic for
size arithmetic and alignment masks. Unsigned wraparound is defined behavior
and not a defect; the manifest records this exclusion and reason. All other
safety checks remain enabled.

The host allocator harness also uses a fixed-slot TCB model for host
allocation instead of an unbounded CBMC allocator arena so the bounded proof
stays deterministic and within the CI runtime budget. Supported allocation
sizes map to explicit slots; any unsupported size reaches a fail-closed stub
assertion.

The four Stage 1a-2 task harnesses use 8-bit object addressing and all seven
safety checks remain enabled. Their declared unwinding bounds are `abortTask`
four, `rawTaskLockAcquire` two, `rawTaskUnregister` six,
`zomTaskCurrentThreadIsRaw` six, `__zom_task_join` five, and the diagnostic
message comparison sixty-four. The Linux harnesses share the bounded 256-byte
mapping and 64-byte guard model and the 16-byte storage base offset TCB; the
production 256 KiB mapping and architecture guard values remain unchanged
outside `ZOM_FORMAL_CBMC`. The Darwin harness uses the bounded libSystem
pthread and task slot model and declares the 256 KiB stack size contract.

## Runner Usage

```sh
tests/formal/cbmc/run.sh list
tests/formal/cbmc/run.sh verify-manifest
CBMC_BIN=/path/to/cbmc ZOM_FORMAL_OUTPUT_DIR=/tmp/zom-formal-output \
  tests/formal/cbmc/run.sh run --tier tier0 --mutation
CBMC_BIN=/path/to/cbmc ZOM_FORMAL_OUTPUT_DIR=/tmp/zom-formal-output \
  tests/formal/cbmc/run.sh run --tier tier0 --harness cbmc-refcount
```

Environment variables:

- `CBMC_BIN`: required for `run`; must point to CBMC 6.11.0.
- `ZOM_FORMAL_OUTPUT_DIR`: optional output directory; defaults to a
  sibling `zom-formal-output` directory next to the repository. It must be
  outside the repository. Logs are written to its `logs/` directory and the
  machine-readable receipt to `assurance-run.json`.

Exit codes:

- `0`: success.
- `1`: verification, contract, or mutation failure.
- `2`: usage error or missing, unsupported, or misconfigured tool.

No harness, entry, or mutation is skipped silently.

## Mutation Rationale

- `refcount-drop-max-guard.patch`: drops the UINT64_MAX guard in retain.
- `panic-format-total-limit.patch`: replaces the reserved-newline total limit
  with the full buffer size and widens the detail share by two bytes so the
  missing headroom is observable in the bounded maximum-record scenario.
  Without the companion cap adjustment, the result is behaviorally equivalent
  under the existing 7104-byte detail cap and the mutant would survive.
- `panic-abort-exit-code.patch`: changes the panic exit status from 101 to
  100.
- `host-alloc-drop-magic-check.patch`: removes the header magic comparison
  from header validation.
- `entry-process-exit-status.patch`: discards the forwarded status and exits
  with 0.
- `freestanding-alloc-drop-zero-size-sentinel.patch`: returns null instead of
  the canonical zero-size sentinel from `__zom_alloc`.
- `freestanding-alloc-aba-tag-stuck.patch`: drops the ABA tag increment in
  `zomPushBlock` so a reused block can match a stale tag.
- `freestanding-alloc-refill-carve-zero.patch`: starts the refill carve at
  block index zero so the live chunk base is pushed onto the free list.
- `freestanding-alloc-drop-block-overflow.patch`: removes the `UINT64_MAX`
  block rounding overflow guard.
- `freestanding-alloc-drop-free-alignment.patch`: removes the 16-byte pointer
  alignment guard in `__zom_free`.
- `freestanding-alloc-ignore-munmap-failure.patch`: discards the
  `zomUnmapPages` failure result in `__zom_free`.
- `task-linux-spawn-clone-flags.patch`: drops `kCloneChildSetTid` from the
  spawn clone flags so the clone ABI contract changes.
- `task-linux-raw-unregister-skip.patch`: skips `rawTaskUnregister` at the end
  of `zomRunRawTask` so the raw record remains linked.
- `task-linux-join-result-after-unmap.patch`: moves the result read after
  `munmap` so the unmap poison is returned instead of the published result.
- `task-darwin-join-result-after-free.patch`: moves the result read after
  `free` so the poisoned task slot is returned instead of the published
  result.

## Manifest Contract

`tests/formal/assurance-manifest.json` is deterministic canonical JSON:
sorted keys, two-space indentation, ASCII-only content, and a trailing
newline. It contains no versioned schema fields, timestamps, paths, commit
identifiers, or internal version suffixes. `verify-manifest` checks canonical
encoding, forbidden keys and tokens, pinned tool digests, harness and stub
file alignment, mutation alignment, and deferred component coverage.
