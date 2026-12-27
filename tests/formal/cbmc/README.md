# RFC 0071 Track A Layer 1 Stage 1a-0 CBMC Proof Bundles

This directory contains the bounded CBMC proof bundles for the RFC 0071 Stage
1a-0 runtime surface. Each bundle is a real two-pass CBMC run over the
production runtime source, with explicit trusted computing base (TCB) models
under `stubs/`, independent mutation patches under `mutations/`, and a
machine-checked contract in `tests/formal/assurance-manifest.json`.

## Scope

Modeled runtime components:

- `runtime/refcount.h`: reference count initialization, retain, release,
  underflow, and destroy/free handoff.
- `runtime/panic.c`: panic record formatting, limits, escaping, write loop,
  signal mask, coverage flush, and exit status.
- `runtime/alloc.c`: host allocator validation, zero-size sentinels, zeroed
  allocation, realloc, deallocation, layout validation, overflow, and out of
  memory paths.
- `runtime/entry.c` and `runtime/process.c`: argc/argv/envp forwarding, exit
  status forwarding, and coverage flush ordering.

Deferred components are recorded in the manifest under `deferred_components`:
the freestanding allocator (`runtime/freestanding-alloc.c`), the raw-clone
task layer (`runtime/task/task-*`, `task-linux.c`, `task-darwin.c`, `task.h`),
the Linux entry trampoline (`runtime/task/trampoline-linux.S`), and the
unimplemented RFC 0063 and RFC 0064 primitives.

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

No `<stdatomic.h>` dependency is introduced. All stubs live under
`tests/formal/cbmc/stubs/`. The syscall stub has an explicit fail-closed
unknown syscall path that executes `__CPROVER_assert(0, ...)` followed by
`__CPROVER_assume(0)`.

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

## Manifest Contract

`tests/formal/assurance-manifest.json` is deterministic canonical JSON:
sorted keys, two-space indentation, ASCII-only content, and a trailing
newline. It contains no versioned schema fields, timestamps, paths, commit
identifiers, or internal version suffixes. `verify-manifest` checks canonical
encoding, forbidden keys and tokens, pinned tool digests, harness and stub
file alignment, mutation alignment, and deferred component coverage.
