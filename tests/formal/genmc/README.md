# RFC 0071 Track A Layer 2 Stage 1b GenMC Weak-Memory Proof Bundles

This directory contains the bounded GenMC weak-memory proof bundles for the
RFC 0071 Track A Layer 2 Stage 1b runtime concurrency surface. Each bundle is
run under both the RC11 and IMM memory models with `--disable-mm-detector`
and `--disable-estimation`, with explicit trusted computing base (TCB) models
under `stubs/`, independent mutation patches under `mutations/`, and a
machine-checked contract in `tests/formal/assurance-manifest.json`.

## Scope

Stage 1b covers the three implemented runtime concurrency primitives:

- `runtime/refcount.h`: concurrent `zomRefCountRetain` and
  `zomRefCountRelease` acquire/release payload ordering, single final release
  transition, acquire fence observation of prior payload writes, and single
  destroy and free handoff without premature free, underflow, overflow, or
  use after free.
- `runtime/freestanding-alloc.c`: the Treiber free-list push and pop contract
  modeled as a closed 64-bit packed `(tag, slot_index)` bounded-slot stack
  with acquire head load, relaxed block link load and store, acquire-release
  compare-and-exchange on success with acquire failure ordering, and a
  monotonic ABA tag increment on every successful push and pop. Concurrent
  pop/pop, push/push, and pop/push cycles check exclusive ownership, block
  conservation, monotonic tag, lost-block absence, ABA absence, and use after
  free absence.
- `runtime/panic.c`: the panic spin lock in `panicLockAcquire` on
  `gPanicLock`, compiled directly with `-DZOM_FORMAL_GENMC`. Exactly one
  winning panic thread writes the record and models process termination with
  exit status 101, while every losing thread observes termination through the
  external hook and exits cleanly without writing, releasing the lock, or
  observing partial shared record state.

The RFC 0063 atomics, memory ordering, futex, channel, and select primitives
and the RFC 0064 work-stealing scheduler and cancellation primitives are not
implemented in the runtime. Their Stage 2 GenMC harnesses remain deferred and
are recorded in `deferred_components`; Stage 1b does not create empty
harnesses for unimplemented primitives.

No production file under `tests/formal/genmc/` or `runtime/` adds a
standard C atomics header dependency. All atomic operations use compiler
`__atomic` builtins.

## Provenance and Tool Identity

The pinned verifier is the official GenMC v0.20.0 tag archive. The manifest
pins the SHA-256 digest of the source tarball and the immutable digest of the
official container image:

- Source archive `genmc-v0.20.0.tar.gz`:
  `8abdb9d0a758a16197fbdd7dca233c058edd18940734ce8398bcd6ec671963ae`
- Container image `genmc/genmc` tag `v0.20.0`:
  `sha256:a01682f5a7ec385efc4415f536b0afcafc47523a987af036dae62169c04fa709`

The manifest contract rejects path separators in string values outside the
Layer 4 specifications section, so `tools.genmc.docker.repository` stores the
Docker Hub repository `genmc/genmc` as the two-element list
`["genmc", "genmc"]`; the runner verifies the exact two elements, tag, and
digest. The exact CLI invocation used by the runner is:

```
genmc --rc11|--imm --disable-mm-detector --disable-estimation \
  [spin flags] -- [clang flags] <input.c>
```

Build or extract GenMC outside the repository. On hosts without Docker,
download and verify the tarball outside the repository, build with the host
C++23 toolchain and LLVM, and point `GENMC_BIN` at the resulting executable or
a wrapper that sets its runtime library search path. Never place downloaded
archives or build trees inside the repository.

The runner fails closed with exit code 2 when `GENMC_BIN` is missing, is not
executable, does not report `GenMC v0.20.0`, or does not document the
required `--rc11`, `--imm`, `--disable-mm-detector`, `--disable-estimation`,
and `--mode` options.

## Trusted Computing Base and Bounds

Every harness declares its bounds in this README and in its manifest tier
record. The manifest also records the exact expected complete and blocked
execution counts for each harness, model, and tier. The runner rejects any
mismatch, any execution-bound overflow, and any zero-complete run, so silent
loop truncation, bound exhaustion, or estimation-mode false passes cannot
succeed.

### GenMC tool model

GenMC v0.20.0 RC11 and IMM stateless model checking, its clang and LLVM
frontend compilation, and the GenMC thread scheduler are trusted. The pinned
tool identity is verified by version output and the container digest. The
runner rejects any `Arbitrary inline assembly not supported` warning and any
warning not explicitly allowlisted for that harness, model, and tier. The
only allowlisted GenMC v0.20.0 diagnostics are:

- `WARNING: In-place revisiting and symmetry reduction have no effect under dependency-tracking models`
  for IMM runs.
- `WARNING: Atomic xchg support is experimental under dependency-tracking models!`
  for IMM runs that execute `__atomic_exchange_n`.
- `WARNING: Cannot get variable naming info!` with its bug-report follow-up
  line for the production `panic.c` debug metadata.

### 128-bit hardware compare-and-exchange to 64-bit packed bounded-slot abstraction

Production `zomPopBlock` and `zomPushBlock` operate on the 16-byte aligned
`ZomFreeHead` pointer and tag pair with the x86-64 `lock cmpxchg16b`
instruction or the AArch64 `ldaxp` and `stlxp` loop. GenMC cannot compile
that inline assembly, so `genmc-freestanding-alloc-treiber.c` is a closed
contract model that packs the monotonic 32-bit tag and a bounded slot index
into one 64-bit atomic head word with the same observable operations:

- acquire head load of the packed head word;
- relaxed atomic block link load and store;
- acquire-release compare-and-exchange on success with acquire ordering on
  failure;
- monotonic tag increment on every successful pop and push.

The declared TCB assumption is that the 128-bit hardware compare-and-exchange
is a single atomic read-modify-write with the same modification order and
acquire-release ordering semantics as the 64-bit packed head word. Block
pointers are abstracted as slot indices in a fixed slot table; real
addresses, page-refill mapping, size-class arithmetic, futex refill locking,
and allocator callers remain outside this weak-memory contract model. The
bounded slot count, worker count, and per-worker operation count are declared
per tier in the manifest.

### Panic external-termination TCB

`genmc-panic-lock.c` includes production `runtime/panic.c` directly with
`-DZOM_FORMAL_GENMC` and compiles the POSIX branch by undefining `__linux__`
so the Linux raw syscall inline assembly is not compiled. Under
`ZOM_FORMAL_GENMC`, production `panicLockAcquire` omits the `pause` and
`yield` inline assembly and calls the external termination-observation hook
`__zom_genmc_panic_terminated()` on each spin iteration. Outside
`ZOM_FORMAL_GENMC`, `runtime/panic.c` preprocesses byte-identically to the
base commit with zero diff.

The TCB stub in `stubs/panic_genmc_stub.c` and the minimal headers in
`stubs/include/` model the signal, write, and process-exit boundary:

- `signal` validates the SIGPIPE ignore request and records one call;
- `write` validates stderr, bounded record length, the panic prefix and
  trailing newline, and the single-writer invariant, publishes a bounded
  shared record summary, and records completion;
- `_Exit` validates exit status 101, the held panic lock, one record write,
  and record completion, stores the shared exit status, release-signals the
  termination flag, and ends the winning thread cleanly;
- losing threads spin through the production lock loop, observe the
  termination flag with acquire ordering, assert the complete published
  record summary and exit status, and end cleanly without writing;
- the panic lock is intentionally never released.

Actual kernel process termination, raw syscalls, stderr transport, and full
byte storage of the 8192-byte panic buffer are outside the model. Thread
count and spin exploration are bounded by the tier definitions and the
termination observation hook. Tier 0 uses two panic threads with default
spin-assume handling; Tier 1 raises the panic thread bound to three threads.

### Refcount allocator boundary

`genmc-refcount.c` includes production `runtime/refcount.h` directly. The
stub in `stubs/refcount_genmc_stub.c` models `zomFreestandingAllocAbort` as a
fail-closed assertion and `__zom_free` as a single-free recorder that poisons
the freed payload. Thread count, retain cycle count, and control-block count
are bounded per tier in the manifest.

### Tier bounds and expected exploration counts

| Harness | Tier | Bounds | RC11 complete/blocked | IMM complete/blocked |
|---|---|---|---|---|
| `genmc-refcount` | tier0 | 3 threads (main plus 2 workers), 1 retain cycle, 1 control block, no explicit spin loop | 5/7 | 5/9 |
| `genmc-refcount` | tier1 | 3 threads (main plus 2 workers), 2 retain cycles, 1 control block, no explicit spin loop | 10/14 | 10/20 |
| `genmc-freestanding-alloc-treiber` | tier0 | 3 threads (main plus 2 workers), 2 slots, worker ops 2 and 1, default spin-assume compare-exchange retry loops | 2706/64 | 2706/70 |
| `genmc-freestanding-alloc-treiber` | tier1 | 3 threads (main plus 2 workers), 3 slots, worker ops 3 and 1, default spin-assume compare-exchange retry loops | 29034/673 | 29034/683 |
| `genmc-panic-lock` | tier0 | 3 threads (main plus 2 panic threads), default spin-assume with termination hook | 6/3 | 6/3 |
| `genmc-panic-lock` | tier1 | 4 threads (main plus 3 panic threads), default spin-assume with termination hook | 216/42 | 216/42 |

Blocked executions are executions pruned by GenMC spin-assume or join
blocking after an assumption on progress fails; their exact counts are part
of the manifest contract and must remain stable. Complete executions must be
positive and match the manifest exactly.

## Proof Bundles and Mutations

Each harness has two seeded mutation patches. The runner applies every patch
to a temporary copy outside the repository, compiles the mutated source, and
runs both RC11 and IMM. A mutation is killed only when GenMC exits with status
42, reports `*** Verification unsuccesful.`, names a recognized verification
error, and emits an error graph.

| Harness | Property summary | Mutations |
|---|---|---|
| `genmc-refcount` | final release ordering, single final release, single destroy/free, no underflow or overflow | `refcount-relaxed-release.patch`, `refcount-drop-acquire-fence.patch` |
| `genmc-freestanding-alloc-treiber` | exclusive ownership, block conservation, monotonic tag, no ABA, no lost block, no use after free | `freestanding-alloc-aba-tag-stuck.patch`, `freestanding-alloc-relaxed-head-load.patch` |
| `genmc-panic-lock` | single panic writer, exit status 101, clean loser termination, no partial observation, lock never released | `panic-lock-non-atomic.patch`, `panic-lock-relaxed-split.patch` |

Every patch applies cleanly with both `git apply --check` and
`patch --dry-run`. Each mutation must be killed under both RC11 and IMM.

## Local Usage

Build or extract GenMC outside the repository, then run from the repository
root:

```
tests/formal/genmc/run.sh verify-manifest
tests/formal/genmc/run.sh list
GENMC_BIN=/path/outside/repo/genmc \
  ZOM_FORMAL_OUTPUT_DIR=/path/outside/repo/genmc-output \
  tests/formal/genmc/run.sh run --tier tier0 --mutation
GENMC_BIN=/path/outside/repo/genmc \
  ZOM_FORMAL_OUTPUT_DIR=/path/outside/repo/genmc-output-tier1 \
  tests/formal/genmc/run.sh run --tier tier1 --mutation
```

`ZOM_FORMAL_OUTPUT_DIR` must be outside the repository. The default output
directory is a sibling of the repository. The runner writes per-run logs under
`logs/` and a deterministic `assurance-run.json` receipt recording the tool
version line, binary digest, manifest digest, tier, mutation flag, repository
head SHA, repository dirty flag, per-model complete and blocked counts,
allowlisted warnings, and mutation kill results. The final clean commit must
produce a receipt with `dirty=false` and the exact committed head SHA.

Optional environment variables:

- `GENMC_TIMEOUT_SECONDS`: positive integer per GenMC invocation timeout
  (default 240). A timeout fails closed.
- `ZOM_FORMAL_OUTPUT_DIR`: output directory outside the repository.

## CI Usage

The `formal-verification` workflow runs `tests/formal/genmc/run.sh
verify-manifest` and `tests/formal/genmc/run.sh list` in the
`manifest-contract` job. It adds two jobs:

- `genmc-tier0`: runs on pull request, push, and workflow dispatch with
  `timeout-minutes: 15`.
- `genmc-tier1`: runs on schedule, push, and workflow dispatch with
  `timeout-minutes: 30`.

Both jobs pull `genmc/genmc` by the exact pinned digest, verify the image
`RepoDigests` contains that digest with `docker image inspect`, and execute
the container with `--rm --network none`, a read-only repository mount, and a
writable output directory passed as `ZOM_FORMAL_OUTPUT_DIR`. They run
`verify-manifest` and `run --tier tier0|tier1 --mutation` inside the
container, upload the logs directory as an artifact with
`if-no-files-found: error`, and fail on any missing artifact, warning outside
the allowlist, count mismatch, surviving mutation, timeout, or non-zero exit.
