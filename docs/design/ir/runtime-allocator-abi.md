# Managed Allocator Runtime ABI

This non-normative note describes the hosted managed heap allocator ABI
delivered by the runtime archive and the compiler boundaries that authenticate
it. It records the implemented Phase G1 slice and the source-level boundary
that remains fail-closed.

## Authority And Status

Evidence date: 2026-12-25.

The implemented contract covers both the RFC 0063 Slice 0 freestanding
allocator in `runtime/freestanding-alloc.h` and `runtime/freestanding-alloc.c`
with the header-only reference-count primitive in `runtime/refcount.h`, and the
hosted C11 managed heap allocator ABI in `runtime/alloc.h` and `runtime/alloc.c`.
Their shared LIR authentication lives in
`compiler/lir/verify/lir-verifier.cc`, its LLVM declaration and required-symbol
propagation in `compiler/backend/llvm/llvm-translator.{h,cc}`, the hosted
link-request construction in `compiler/artifact/link/hosted-link-plan.{h,cc}`,
the executable-inspection boundary in
`compiler/artifact/publication/executable-inspector.cc`, and the native
publication consumer in `tools/zomc/zomc-native.cc`. The runtime archive
contains the allocator members and is exercised by the C ABI test, the runtime
unit tests, and the hosted publication integration test.

The hosted family deliberately uses the `__zom_heap_*` symbol prefix so it
does not collide with the `__zom_alloc(size)` and `__zom_free(ptr, size)`
entries reserved by RFC 0063 and RFC 0064. The RFC 0063 Slice 0 entries are now
implemented by the freestanding runtime archive object and authenticated by the
same LIR runtime closure. The hosted design is recorded as a formal RFC 0052
draft in
[`docs/rfc/0068-hosted-heap-allocator-abi-and-executable-verification.md`](../../rfc/0068-hosted-heap-allocator-abi-and-executable-verification.md).
The RFC is still `DRAFT` with no recorded approvers.

The source language does not yet lower `new` or `delete` to this ABI. A `new`
expression parses, but its callee currently fails closed in the checker as a
symbol used in value context (`ZOM3002`); `NewExpression` has no admitted
HIR/MIR lowering. `delete` remains rejected by the parser (`ZOM2056`), and
source `extern "C"` declarations in the reserved `__zom_` runtime domain remain
rejected (`ZOM4127`). Chapter [14 Memory Management](../../spec/chapters/14-memory-management.md)
continues to define no built-in allocate/deallocate primitive or shared
ownership handle. Extending language syntax, semantic types, or closed HIR/MIR
enums is an RFC 0052 contract change and is outside this slice.

## Role In The Pipeline

```mermaid
flowchart LR
    R["runtime/alloc.c"] --> A["libzom_runtime.a"]
    L["LIR runtime ExternalSymbol"] --> V["LirStructuralVerifier"]
    V --> T["LLVM translation and object emission"]
    T --> S["Sorted required runtime symbols"]
    S --> H["makeHostedExecutableLinkRequest"]
    A --> H
    H --> P["LinkPlanVerifier"]
    P --> I["ExecutableImageInspector"]
    I --> X["Published host executable"]
```

The allocator has two independent consumers:

- C callers and runtime unit tests link `libzom_runtime.a` directly and call
  the four exported C ABI entries.
- LIR modules declare the runtime symbols, pass the structural verifier, and
  lower through LLVM. The translator reports which runtime symbols remain
  referenced after optimization; the artifact hosted-link helper projects them
  into the executable inspection profile so the linker and inspector require
  each one exactly once.

The current production lowering does not emit allocator `ExternCall`
terminators because no admitted source construct produces a heap allocation.
The backend path is nevertheless live and verified: a hand-built LIR module in
`llvm-translation-test` reaches LLVM, native object emission, and a direct C
link, and `allocator-publication-test` drives the same verified LIR probe
through the production hosted link-plan, executable-inspection, and publication
interfaces at `-O0` and `-O2`.

## Representation

`runtime/alloc.h` exports four hosted C11 entries with explicit 64-bit unsigned
sizes and alignments:

- `void* __zom_heap_alloc(uint64_t size, uint64_t alignment)`
- `void* __zom_heap_alloc_zeroed(uint64_t size, uint64_t alignment)`
- `void* __zom_heap_realloc(void* pointer, uint64_t oldSize, uint64_t newSize, uint64_t alignment)`
- `void __zom_heap_dealloc(void* pointer, uint64_t size, uint64_t alignment)`

`runtime/freestanding-alloc.h` exports the RFC 0063 Slice 0 freestanding
entries with explicit 64-bit unsigned sizes:

- `void* __zom_alloc(uint64_t size)`
- `void __zom_free(void* pointer, uint64_t size)`

The LIR representation is the existing closed `ExternalSymbol` and
`Terminator::ExternCall` machinery. No new statement, terminator, value type,
or MIR operation is introduced. The accepted declarations are:

| Symbol | Result | Parameters |
|---|---|---|
| `__zom_heap_alloc` | opaque pointer | `i64 size`, `i64 alignment` |
| `__zom_heap_alloc_zeroed` | opaque pointer | `i64 size`, `i64 alignment` |
| `__zom_heap_realloc` | opaque pointer | `ptr pointer`, `i64 oldSize`, `i64 newSize`, `i64 alignment` |
| `__zom_heap_dealloc` | unit | `ptr pointer`, `i64 size`, `i64 alignment` |
| `__zom_alloc` | opaque pointer | `i64 size` |
| `__zom_free` | unit | `ptr pointer`, `i64 size` |

The C11 implementation never calls `aligned_alloc`. Every nonzero allocation
allocates `size + 2 * alignment - 1 + sizeof(AllocHeader)` bytes with `malloc`,
rounds the user address up to the requested alignment, and advances one more
alignment when that address would be sentinel-shaped, so no live allocation
pointer can be confused with a zero-size sentinel. It stores an `AllocHeader`
containing the original base pointer, size, alignment, and magic immediately
before the user address. The header makes `__zom_heap_dealloc` and
`__zom_heap_realloc` reject a mismatched size or alignment before touching the
host allocator; validation also recomputes the aligned user address from the
recorded base pointer and rejects a pointer that does not match it. This avoids
the C11 `aligned_alloc` size-multiple requirement and the missing `aligned_alloc`
surface on older macOS deployment targets.

### Freestanding Allocator And Reference Count

On Linux x86-64 and AArch64, `runtime/freestanding-alloc.c` is compiled as its
own object target with `-ffreestanding -nostdlib -fno-sanitize=all` and archived
into `libzom_runtime.a`. `nm -u` on the delivered object reports no undefined
symbols: it uses raw `mmap`, `munmap`, `write`, and `exit_group` syscalls, has
no libc, pthread, TLS, or libatomic dependency, and never calls the allocator
from a libc runtime. Darwin provides the same C ABI with `mmap`, `munmap`,
`pthread_mutex_t`, `write`, and `_Exit` for the macOS CI build and tests.

Small allocations use fixed size classes that are multiples of 16 bytes up to
4096 bytes. Each class owns a lock-free Treiber stack whose head is a packed
128-bit `{pointer, tag}` pair updated with inline `lock cmpxchg16b` on x86-64 or
an inline `ldaxp`/`stlxp` loop on AArch64, so no `libatomic` call is emitted.
The tag increments on every successful push and pop to close the ABA window.
Page refill takes a short raw `ZOM_SYS_FUTEX` lock on Linux (a POSIX
`pthread_mutex_t` on Darwin) to map a 64 KiB chunk and carve it into blocks;
the common free-list path never takes that lock. Allocations larger than the
largest size class map and unmap page-granularity storage directly. Every
returned block is 16-byte aligned. A zero-size request returns the canonical
non-null sentinel `(void*)(uintptr_t)(0 - 16)`; `__zom_free` accepts null with
zero size, that sentinel with zero size, or a live allocation with its recorded
size, and aborts through the raw panic path on invalid pointers, size overflow,
or out-of-memory instead of returning null. The raw panic writes the diagnostic
to stderr and exits with status 70 through `exit_group` on Linux or `_Exit` on
Darwin.

`runtime/refcount.h` provides header-only `static inline` `zomRefCount*`
primitives without adding any `__zom_` LIR symbol. The 64-bit count uses
compiler atomics; the final decrement performs an acquire fence after the count
reaches zero and before the payload destructor runs and the block returns to
the freestanding pool. Overflow at `UINT64_MAX`, underflow at zero, and misuse
of a zero count abort through the same raw panic path.

## Thread Boundary

The hosted allocator uses libc `malloc`/`free`, whose thread caches depend on
TLS. Linux raw-clone runtime tasks created by `__zom_task_spawn` do not set
`CLONE_SETTLS` and share the creator's TLS pointer, so calling libc allocation
from such a task is unsafe. The task runtime registers each raw task's kernel
TID before the entry thunk runs and unregisters it after the thunk returns. The
allocator calls `zomTaskCurrentThreadIsRaw` before any host allocation call;
when the calling thread is a registered raw task, it terminates through the
raw-syscall abort path with `ZOM_TASK_SPAWN_ABORT_EXIT_STATUS` instead of
reaching libc. Threads initialized by the hosted C runtime (the process main
thread, libc-created threads, and macOS pthread tasks) pass the check.

## Production Profile

The runtime archive exports the following behavior:

- A nonzero power-of-two alignment is required. Zero, non-power-of-two, and
  unrepresentable alignments panic through `__zom_panic`.
- A zero-size request never calls the host allocator. It returns the canonical
  non-null negative sentinel `(void*)(uintptr_t)(0 - alignment)`, which is
  aligned for the requested alignment and distinct for every alignment.
  `__zom_heap_dealloc` and `__zom_heap_realloc` recognize the sentinel and
  never pass it to `free`. Any sentinel-shaped value for a different alignment
  fails as a layout error without being dereferenced; validation checks that
  exact negative-power-of-two shape rather than rejecting live pointers by
  their top bit. Low addresses that cannot hold a runtime allocation fail the
  same way before the header is read.
- Multiplication and rounding overflow checks cover the over-aligned layout.
  Allocation failure and overflow panic through `__zom_panic`; the ABI never
  returns null.
- `__zom_heap_alloc_zeroed` returns zero-filled user bytes while preserving
  the metadata header before the aligned user address.
- `__zom_heap_realloc` preserves `min(oldSize, newSize)` leading bytes and the
  requested alignment. Growing, shrinking, null-to-allocation, sentinel-to-
  allocation, and release-to-zero-size transitions are defined. A zero
  `newSize` releases the old storage and returns the canonical sentinel.
- Null with size zero is a no-op for `__zom_heap_dealloc`; null with a nonzero
  size, a sentinel with a nonzero size, a live pointer with size zero, a
  pointer whose address is not aligned to the requested alignment, and a live
  pointer whose header size or alignment differs from the call layout panic as
  layout or pointer-alignment errors.

### Pointer Precondition And Limited Layout Validation

`pointer` passed to `__zom_heap_realloc` or `__zom_heap_dealloc` must be null,
the canonical sentinel for `alignment`, or a live allocation produced by this
ABI with the exact recorded `size` and `alignment`. Passing a foreign, interior,
freed, or otherwise non-live pointer violates the caller contract. The
implementation validates alignment, sentinel shape, and low-address bounds
before reading any metadata, and validates the readable metadata header for a
live allocation; it cannot prove liveness of an arbitrary supplied address
without dereferencing it, so it does not promise a safe panic for a non-live
pointer.

The LIR structural verifier authenticates the closed runtime symbol set:
`__zom_panic`, `__zom_abort_panic`, `__zom_task_spawn`, `__zom_task_join`,
`__zom_alloc`, `__zom_free`, `__zom_heap_alloc`, `__zom_heap_alloc_zeroed`,
`__zom_heap_realloc`, `__zom_heap_dealloc`, and `__zom_runtime_exit`. Normal-path drop cleanup is
compiler-side structured glue or a module-local vtable thunk; no runtime drop
entry is authenticated or emitted. Runtime
declarations outside that set fail with `ExternSymbolNotInRuntimeDomain`;
declarations with a malformed signature fail with `CarrierMismatch` (or the
existing panic signature fault). A C-namespace declaration cannot claim the
`__zom_` prefix, and a runtime declaration cannot omit it. The same verifier
rejects every module-defined function symbol (external or internal linkage)
whose name starts with `__zom_`, and restricts function symbols to an ASCII
letter-or-underscore first character followed by ASCII letters, digits,
underscores, or dots. Control characters, NUL, whitespace, and other punctuation
are rejected at the LIR verification boundary, so LLVM's pre-mangled `0x01`
prefix projection cannot turn a definition into a reserved ELF or Mach-O
runtime symbol.

After LLVM optimization, the translator collects runtime declarations that
still have uses, sorts them in ASCII order, and returns them as
`requiredRuntimeSymbols()`. `makeHostedExecutableLinkRequest` prefixes them for
the target object format (`__zom_*` on ELF, `___zom_*` on Mach-O), ensures
`__zom_runtime_exit` is included, and records the sorted set in the executable
inspection profile. The executable inspector requires each recorded symbol to
be defined exactly once, rejects any undefined symbol in the runtime reference
domain, and validates that each tracked definition is an ELF `STT_FUNC` symbol
in a `SHT_PROGBITS` section carrying both `SHF_ALLOC` and `SHF_EXECINSTR` whose
address range (and ELF size) is covered by one executable `PT_LOAD` with valid
virtual-address and file bounds and matching file-offset to virtual-address
delta for the section and symbol, or a Mach-O `N_SECT` external symbol in an
instruction-attributed section whose virtual and file ranges lie inside the
image and its owning executable `LC_SEGMENT_64` segment with matching
file-offset to virtual-address delta. No hardcoded allocator list exists in
the inspector or linker.

## Verified Guarantees

The independent LIR verifier proves:

- the runtime symbol belongs to the authenticated closed set;
- the allocator result and parameter carriers match the C ABI table above;
- every call argument carrier matches its declaration and every call has the
  declared arity;
- unit-returning calls carry no destination slot and pointer-returning calls
  store into a pointer slot;
- no module-defined function symbol occupies the reserved runtime domain, and
  every function symbol uses the safe ASCII symbol charset.

The LLVM translator emits declarations from the verified LIR signature through
the existing C ABI lowering and verifies the module before and after
optimization. The executable inspector proves format, machine, entry,
required-runtime-symbol uniqueness, executable-section and executable-segment
mapping with file bounds, unresolved runtime-reference absence, and the ELF
interpreter path before publication.

The runtime unit tests prove:

- normal allocations for alignments `1..4096` and representative sizes are
  writable and aligned;
- zeroed allocations are zero-filled and writable;
- zero-size requests return the canonical sentinel for all tested alignments
  and accept deallocation;
- realloc preserves content and alignment when growing and shrinking, and
  handles null, sentinel, and zero-size transitions;
- invalid alignment, invalid layout on live allocations, pointer
  misalignment, and size overflow abort through the runtime panic path with
  stable messages;
- calls from a Linux raw-clone runtime task terminate through the raw abort
  path with the stable raw-task message;
- out-of-memory allocation aborts through the runtime panic path in
  non-AddressSanitizer builds;
- freestanding allocations return 16-byte-aligned writable blocks for small
  size classes and page-granularity large blocks, return and accept the
  zero-size sentinel symmetrically, and reject invalid frees, size overflow,
  and out-of-memory through the raw exit path;
- the freestanding Treiber free lists survive multithreaded allocate/free
  pressure, and a Linux raw-clone task with no TLS can allocate, free, and use
  the zero-size sentinel through `__zom_alloc`/`__zom_free`;
- the reference-count primitive balances concurrent retain/release operations,
  destroys and returns the payload only on the final release, and panics
  through the raw exit path on overflow, underflow, and zero-count misuse;
- the delivered freestanding allocator object has no undefined external
  symbols.

## Identity, Lineage, And Determinism

The allocator ABI carries no semantic identity or lineage. Its symbol names are
fixed by the runtime archive and the LIR runtime domain contract. Required
runtime symbols are sorted with a bytewise ASCII comparator, so the inspection
profile and link plan are deterministic and independent of LIR declaration
order. The LIR structural verifier keeps the existing closed fault enum; the
allocator adds no new fault kind, statement kind, terminator kind, or codec tag.

## Inspection And Native Verification

- `tests/unittests/runtime/alloc-test.cc` exercises the C ABI directly,
  including panic subprocesses and the raw-task rejection boundary.
- `tests/unittests/runtime/freestanding-alloc-test.cc` exercises the RFC 0063
  freestanding allocator directly, including size classes, large mappings,
  sentinel and invalid-free boundaries, overflow and OOM raw exits, the
  multithreaded Treiber-stack stress, and a Linux raw-clone task with no TLS.
- `tests/unittests/runtime/refcount-test.cc` covers count transitions, final
  payload destruction and pool return, overflow/underflow/misuse panics, and
  concurrent retain/release balance.
- `tests/tools/check-freestanding-alloc-symbols.py` is registered as the
  `freestanding-alloc-symbols` CTest case and runs `nm -u` over the delivered
  freestanding allocator object to require an empty undefined-symbol set.
- `tests/unittests/runtime/runtime-c-abi.c` links the delivered archive and
  exercises normal, zeroed, over-aligned, resized, and sentinel paths from C.
- `tests/unittests/compiler/lir/lir-verifier-test.cc` covers accepted and
  malformed hosted and freestanding allocator declarations, rejects
  unauthenticated runtime symbols, and rejects module-defined functions in the
  reserved runtime domain.
- `tests/unittests/compiler/backend/llvm-translation-test.cc` asserts emitted
  LLVM declarations and sorted required runtime symbols, and links the emitted
  object against the runtime archive with
  `tests/unittests/compiler/backend/allocator-fixture.c` at `-O0` and `-O2`.
  Sanitizer builds link the fixture with AddressSanitizer and set
  `ASAN_OPTIONS=detect_leaks=1` so leak detection checks that the probe
  released every allocation where LeakSanitizer is supported. A second probe
  declares and calls `__zom_alloc`/`__zom_free` and links with
  `tests/unittests/compiler/backend/freestanding-allocator-fixture.c` at `-O0`
  and `-O2`.
- `tests/unittests/compiler/backend/allocator-publication-test.cc` drives
  verified LIR hosted and freestanding allocator probes through
  `makeHostedExecutableLinkRequest`, `LinkPlanVerifier::verify`,
  `linkAndPublish`, the real executable inspector, and host execution at `-O0`
  and `-O2`; a second case injects a missing required runtime symbol and
  asserts rejection before publication. The published executable is linked
  without sanitizer instrumentation, so leak checking belongs to the direct
  fixture test above, where sanitizer builds link the fixture with
  AddressSanitizer and set `ASAN_OPTIONS=detect_leaks=1`. Darwin AddressSanitizer
  disables leak detection by default, so LeakSanitizer coverage applies only
  where the platform supports it.
- `tests/unittests/compiler/artifact/publication/executable-inspector-test.cc`
  verifies that an allocator runtime symbol is required, accepted when defined
  in an executable code section mapped by a matching executable segment, and
  rejected when undefined, duplicated, defined outside an executable code
  section or its bounds, or mapped with a mismatched file-offset to
  virtual-address delta on ELF and Mach-O.
- `tests/unittests/runtime/CMakeLists.txt` and `runtime/CMakeLists.txt` wire
  the allocator into the archive and both runtime test libraries.

## Known Gaps

The freestanding RFC 0063 Slice 0 allocator and reference-count primitives are
implemented as runtime C ABI surfaces; source-level heap operations remain
unimplemented. `new` reaches the checker
but fails closed with `ZOM3002` because the callee symbol is used in value
context; `delete` is rejected by the grammar; source `extern "C"` cannot name
the reserved `__zom_` domain. Implementing language-level allocation requires
an accepted RFC 0052 contract covering syntax, semantic type and ownership
rules, deterministic drop/deallocation lowering, and any required closed-enum
extensions. Until that contract is accepted, the compiler keeps those forms
fail-closed and the runtime ABI is consumed only by direct C callers and
verified LIR modules.
