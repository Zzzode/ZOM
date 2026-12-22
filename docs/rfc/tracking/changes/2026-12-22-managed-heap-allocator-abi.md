# Tracked Change: Hosted Managed Heap Allocator ABI

Date: 2026-12-22
Route: RFC 0052 lightweight tracked change
Owning areas: runtime, compiler/artifact, compiler/lir, compiler/backend/llvm

## Problem

Phase G1 needs a hosted C11 heap allocator ABI for the runtime archive. The
accepted RFC 0063 and RFC 0064 contracts already reserve `__zom_alloc(size)`
and `__zom_free(ptr, size)` for the freestanding mmap-backed concurrency
allocator. Publishing a different `__zom_alloc(size, alignment)` signature in
the same unversioned symbol domain would make the two contracts
indistinguishable to the linker.

## Decision

The hosted managed allocator uses the distinct `__zom_heap_*` symbol family:

- `void* __zom_heap_alloc(uint64_t size, uint64_t alignment)`
- `void* __zom_heap_alloc_zeroed(uint64_t size, uint64_t alignment)`
- `void* __zom_heap_realloc(void* pointer, uint64_t oldSize, uint64_t newSize, uint64_t alignment)`
- `void __zom_heap_dealloc(void* pointer, uint64_t size, uint64_t alignment)`

RFC 0063/0064 `__zom_alloc` and `__zom_free` remain unclaimed for the
freestanding allocator. The hosted family is reachable only from threads
initialized by the hosted C runtime; Linux raw-clone runtime tasks reject calls
through a runtime thread check before any libc allocation call.

## Affected Surfaces

- `runtime/alloc.h`, `runtime/alloc.c`, `runtime/task/task-linux.c`,
  `runtime/task/trampoline-linux.S`, `runtime/task/task.h`
- `compiler/lir/verify/lir-verifier.cc`
- `compiler/artifact/link/hosted-link-plan.{h,cc}`,
  `compiler/artifact/publication/executable-inspector.cc`
- `tools/zomc/zomc-native.cc`
- runtime, LIR, inspector, LLVM translation, and hosted publication tests
- `docs/design/ir/runtime-allocator-abi.md` and related IR notes

## Contract Preservation

- The RFC 0063/0064 freestanding symbol names and signatures are untouched.
- No new LIR statement, terminator, MIR operation, semantic type, or source
  syntax is introduced.
- Source `new` and `delete` remain fail-closed pending an RFC 0052 language
  contract for allocation syntax, ownership, and deterministic cleanup.
- The runtime archive still uses C11 with `C_EXTENSIONS OFF` and
  `-fno-sanitize=all`.

## Verification

- Runtime allocator unit tests cover normal, zeroed, zero-size sentinel,
  over-aligned, realloc grow/shrink, invalid alignment/layout, overflow, OOM,
  and raw-task rejection paths.
- `allocator-publication-test` runs a verified LIR probe through the
  production hosted link-plan, executable inspection, and publication path at
  `-O0` and `-O2`, and rejects a missing required runtime symbol before
  publication.
- `executable-inspector-test` rejects required definitions outside executable
  code sections or outside section bounds.
- `lir-verifier-test` rejects module-defined functions in the `__zom_` domain.
- Repository gates: `scripts/check-format.py`,
  `scripts/check-english-only.py --check`,
  `scripts/check-diff-hygiene.py --check`,
  `scripts/check-no-internal-versioning.py --check`, `scripts/check-rfc.py`,
  `scripts/check-std-usage.py --check`, `scripts/check-clang-tidy.py --check`,
  and `scripts/run-repo-lint.sh`.
