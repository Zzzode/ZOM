# Managed Allocator Runtime ABI

This non-normative note describes the managed heap allocator ABI delivered by
the runtime archive and the compiler boundaries that authenticate it. It records
the implemented Phase G1 slice and the source-level boundary that remains
fail-closed.

## Authority And Status

Evidence date: 2026-12-22.

The implemented contract is the C11 runtime ABI in `runtime/alloc.h` and
`runtime/alloc.c`, its LIR authentication in
`compiler/lir/verify/lir-verifier.cc`, its LLVM declaration and required-symbol
propagation in `compiler/backend/llvm/llvm-translator.{h,cc}`, and the native
link/publication consumer in `tools/zomc/zomc-native.cc`. The runtime archive
contains the allocator members and is exercised by the C ABI test and the
backend native fixture.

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
    S --> N["zomc-native link plan"]
    A --> N
    N --> I["ExecutableImageInspector"]
    I --> X["Published host executable"]
```

The allocator has two independent consumers:

- C callers and runtime unit tests link `libzom_runtime.a` directly and call
  the four exported C ABI entries.
- LIR modules declare the runtime symbols, pass the structural verifier, and
  lower through LLVM. The translator reports which runtime symbols remain
  referenced after optimization; `zomc-native` records those symbols in the
  executable inspection profile so the linker and inspector require each one
  exactly once.

The current production lowering does not emit allocator `ExternCall`
terminators because no admitted source construct produces a heap allocation.
The backend path is nevertheless live and verified: a hand-built LIR module in
the backend test reaches LLVM, native object emission, C linking, and host
execution at `-O0` and `-O2`.

## Representation

`runtime/alloc.h` exports four C11 entries with explicit 64-bit unsigned sizes
and alignments:

- `void* __zom_alloc(uint64_t size, uint64_t alignment)`
- `void* __zom_alloc_zeroed(uint64_t size, uint64_t alignment)`
- `void* __zom_realloc(void* pointer, uint64_t oldSize, uint64_t newSize, uint64_t alignment)`
- `void __zom_dealloc(void* pointer, uint64_t size, uint64_t alignment)`

The LIR representation is the existing closed `ExternalSymbol` and
`Terminator::ExternCall` machinery. No new statement, terminator, value type,
or MIR operation is introduced. The accepted declarations are:

| Symbol | Result | Parameters |
|---|---|---|
| `__zom_alloc` | opaque pointer | `i64 size`, `i64 alignment` |
| `__zom_alloc_zeroed` | opaque pointer | `i64 size`, `i64 alignment` |
| `__zom_realloc` | opaque pointer | `ptr pointer`, `i64 oldSize`, `i64 newSize`, `i64 alignment` |
| `__zom_dealloc` | unit | `ptr pointer`, `i64 size`, `i64 alignment` |

The C11 implementation never calls `aligned_alloc`. Every nonzero allocation
allocates `size + 2 * alignment - 1 + sizeof(AllocHeader)` bytes with `malloc`,
rounds the user address up to the requested alignment, and advances one more
alignment when that address would be sentinel-shaped, so no live allocation
pointer can be confused with a zero-size sentinel. It stores an `AllocHeader`
containing the original base pointer, size, alignment, and magic immediately
before the user address. The header makes `__zom_dealloc` and `__zom_realloc`
reject a mismatched size or alignment before touching the host allocator;
validation also recomputes the aligned user address from the recorded base
pointer and rejects a pointer that does not match it. This avoids the C11
`aligned_alloc` size-multiple requirement and the missing `aligned_alloc`
surface on older macOS deployment targets.

## Production Profile

The runtime archive exports the following behavior:

- A nonzero power-of-two alignment is required. Zero, non-power-of-two, and
  unrepresentable alignments panic through `__zom_panic`.
- A zero-size request never calls the host allocator. It returns the canonical
  non-null negative sentinel `(void*)(uintptr_t)(0 - alignment)`, which is
  aligned for the requested alignment and distinct for every alignment.
  `__zom_dealloc` and `__zom_realloc` recognize the sentinel and never pass it
  to `free`. Any sentinel-shaped value for a different alignment fails as a
  layout error without being dereferenced; validation checks that exact
  negative-power-of-two shape rather than rejecting live pointers by their top
  bit. Low addresses that cannot hold a runtime allocation fail the same way
  before the header is read.
- Multiplication and rounding overflow checks cover the over-aligned layout.
  Allocation failure and overflow panic through `__zom_panic`; the ABI never
  returns null.
- `__zom_alloc_zeroed` returns zero-filled user bytes while preserving the
  metadata header before the aligned user address.
- `__zom_realloc` preserves `min(oldSize, newSize)` leading bytes and the
  requested alignment. Growing, shrinking, null-to-allocation, sentinel-to-
  allocation, and release-to-zero-size transitions are defined. A zero
  `newSize` releases the old storage and returns the canonical sentinel.
- Null with size zero is a no-op for `__zom_dealloc`; null with a nonzero size,
  a sentinel with a nonzero size, a live pointer with size zero, a pointer
  whose address is not aligned to the requested alignment, and a live pointer
  whose header size or alignment differs from the call layout panic as layout
  errors.

The LIR structural verifier authenticates the closed runtime symbol set:
`__zom_panic`, `__zom_abort_panic`, `__zom_task_spawn`, `__zom_task_join`,
`__zom_alloc`, `__zom_alloc_zeroed`, `__zom_realloc`, `__zom_dealloc`,
`__zom_drop`, and `__zom_runtime_exit`. Runtime declarations outside that set
fail with `ExternSymbolNotInRuntimeDomain`; declarations with a malformed
signature fail with `CarrierMismatch` (or the existing panic signature fault).
A C-namespace declaration cannot claim the `__zom_` prefix, and a runtime
declaration cannot omit it.

After LLVM optimization, the translator collects runtime declarations that
still have uses, sorts them in ASCII order, and returns them as
`requiredRuntimeSymbols()`. `zomc-native` prefixes them for the target object
format (`__zom_*` on ELF, `___zom_*` on Mach-O), ensures `__zom_runtime_exit`
is included, and records the sorted set in the executable inspection profile. The executable
inspector requires each recorded symbol to be defined exactly once and rejects
any undefined symbol in the runtime reference domain. No hardcoded allocator
list exists in the inspector or linker.

## Verified Guarantees

The independent LIR verifier proves:

- the runtime symbol belongs to the authenticated closed set;
- the allocator result and parameter carriers match the C ABI table above;
- every call argument carrier matches its declaration and every call has the
  declared arity;
- unit-returning calls carry no destination slot and pointer-returning calls
  store into a pointer slot.

The LLVM translator emits declarations from the verified LIR signature through
the existing C ABI lowering and verifies the module before and after
optimization. The executable inspector proves format, machine, entry,
required-runtime-symbol uniqueness, unresolved-runtime-reference absence, and
the ELF interpreter path before publication.

The runtime unit tests prove:

- normal allocations for alignments `1..4096` and representative sizes are
  writable and aligned;
- zeroed allocations are zero-filled and writable;
- zero-size requests return the canonical sentinel for all tested alignments
  and accept deallocation;
- realloc preserves content and alignment when growing and shrinking, and
  handles null, sentinel, and zero-size transitions;
- invalid alignment, invalid layout (including mismatched recorded alignment
  or size), pointer misalignment, and size overflow abort through the runtime
  panic path with stable messages;
- out-of-memory allocation aborts through the runtime panic path in
  non-AddressSanitizer builds.

## Identity, Lineage, And Determinism

The allocator ABI carries no semantic identity or lineage. Its symbol names are
fixed by the runtime archive and the LIR runtime domain contract. Required
runtime symbols are sorted with a bytewise ASCII comparator, so the inspection
profile and link plan are deterministic and independent of LIR declaration
order. The LIR structural verifier keeps the existing closed fault enum; the
allocator adds no new fault kind, statement kind, terminator kind, or codec tag.

## Inspection And Native Verification

- `tests/unittests/runtime/alloc-test.cc` exercises the C ABI directly,
  including panic subprocesses.
- `tests/unittests/runtime/runtime-c-abi.c` links the delivered archive and
  exercises normal, zeroed, over-aligned, resized, and sentinel paths from C.
- `tests/unittests/compiler/lir/lir-verifier-test.cc` covers accepted and
  malformed allocator declarations and rejects unauthenticated runtime symbols.
- `tests/unittests/compiler/backend/llvm-translation-test.cc` asserts emitted
  LLVM declarations and sorted required runtime symbols, and links the emitted
  object against the runtime archive with
  `tests/unittests/compiler/backend/allocator-fixture.c` at `-O0` and `-O2`.
  Sanitizer builds link the fixture with AddressSanitizer so leak detection
  checks that the probe released every allocation.
- `tests/unittests/compiler/artifact/publication/executable-inspector-test.cc`
  verifies that an allocator runtime symbol is required, accepted when defined,
  and rejected when undefined on ELF and Mach-O.
- `tests/unittests/runtime/CMakeLists.txt` and `runtime/CMakeLists.txt` wire
  the allocator into the archive and both runtime test libraries.

## Known Gaps

Source-level heap operations remain unimplemented. `new` reaches the checker
but fails closed with `ZOM3002` because the callee symbol is used in value
context; `delete` is rejected by the grammar; source `extern "C"` cannot name
the reserved `__zom_` domain. Implementing language-level allocation requires
an accepted RFC 0052 contract covering syntax, semantic type and ownership
rules, deterministic drop/deallocation lowering, and any required closed-enum
extensions. Until that contract is accepted, the compiler keeps those forms
fail-closed and the runtime ABI is consumed only by direct C callers and
verified LIR modules.
