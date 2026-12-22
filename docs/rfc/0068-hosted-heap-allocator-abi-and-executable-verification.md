---
rfc: 68
title: Hosted Heap Allocator ABI And Executable Verification
type: runtime
status: DRAFT
author: ZOM Compiler Team
review-manager: rfc
required-owners: [runtime-memory, concurrency, ir-backend, spec-audit, verification]
approvers: []
created: 2026-12-22
updated: 2026-12-22
area: runtime
requires: [21, 43, 52, 60, 63, 64]
supersedes: []
superseded-by: []
discussion: TBD
decision: TBD
implementation: TBD
tracking-issue: TBD
---

# RFC 0068: Hosted Heap Allocator ABI And Executable Verification

## Summary

This RFC defines the hosted managed heap allocator ABI delivered by the ZOM
runtime archive, the compiler and LIR boundaries that authenticate it, and the
executable-inspection checks that prove a hosted image links the allocator
symbols it requires. The ABI is the `__zom_heap_*` C11 family:
`__zom_heap_alloc`, `__zom_heap_alloc_zeroed`, `__zom_heap_realloc`, and
`__zom_heap_dealloc`. It is deliberately separate from the freestanding
`__zom_alloc` and `__zom_free` entries reserved by RFC 0063 and RFC 0064.

The RFC records the implemented Phase G1 contract as a formal RFC 0052 design
proposal. It remains a draft with no recorded approvers until review assigns
discussion, decision, and implementation tracking. Source-level heap allocation
syntax, ownership, and drop lowering remain outside this contract.

## Motivation

The hosted runtime archive needs a real heap allocator for compiler-emitted
code and direct C runtime callers. Existing contracts reserve
`__zom_alloc(size)` and `__zom_free(ptr, size)` for the freestanding
mmap-backed concurrency allocator described by RFC 0063 and RFC 0064. Those
names have a different calling convention and no alignment argument, so a
hosted allocator cannot reuse them without making the two contracts
indistinguishable to the linker and to executable inspection.

The allocator also crosses several independent trust boundaries:

- C callers and generated object code need a stable C11 ABI with explicit size
  and alignment values so a call site records the complete layout.
- The LIR verifier must authenticate runtime declarations before object
  emission; otherwise a module-defined function could impersonate a runtime
  entry or a malformed declaration could bypass the closed runtime symbol set.
- LLVM optimization may remove allocator calls, so the link plan must report
  the runtime symbols that remain after optimization rather than assuming every
  declaration is used.
- The executable inspector must prove that a published image contains exactly
  one definition of every required runtime symbol in executable, file-backed
  code, not merely that a string appears in a symbol table.

The hosted allocator therefore needs one coherent contract spanning the runtime
archive, LIR verification, LLVM required-symbol reporting, hosted link-plan
construction, and ELF/Mach-O executable inspection.

## Goals

- Define the four hosted `__zom_heap_*` C11 entry points with explicit 64-bit
  size and alignment arguments and opaque pointer results.
- Specify alignment, zero-size sentinel, realloc prefix preservation, pointer
  preconditions, panic behavior, and overflow behavior.
- Keep Linux raw-clone runtime tasks isolated from hosted libc allocation and
  define the C11 build requirements for the runtime archive.
- Authenticate the exact non-variadic LIR signatures and the closed runtime
  symbol domain, while rejecting module-defined function symbols in the
  reserved domain and unsafe symbol spellings.
- Report required runtime symbols after LLVM optimization and project them into
  the target symbol-table spelling in the hosted link plan.
- Prove unique runtime symbol definitions in executable, file-backed code on ELF
  and Mach-O, including segment permission, section bounds, and section
  file-offset to virtual-address correspondence.

## Non-Goals

- Source-level `new` or `delete` lowering, heap ownership semantics, or
  deterministic drop/deallocation lowering. Those remain fail-closed and
  require a separate language contract.
- Changing the RFC 0063/0064 freestanding `__zom_alloc` or `__zom_free`
  contracts or claiming their names for the hosted allocator.
- General garbage collection, finalizers, or weak references.
- New source syntax, semantic type tags, HIR/MIR closed-enum variants, or
  parser grammar for allocation.
- A runtime allocator for arbitrary foreign threads or Linux raw-clone tasks
  that do not have hosted C runtime thread state.
- Compatibility aliases, dual symbol families, or versioned internal names.

## Prior Art

- Rust `GlobalAlloc`: Rust separates a low-level allocator contract with
  explicit `Layout` (size and alignment) from higher-level allocation APIs.
  ZOM copies the explicit size-plus-alignment contract and the rule that an
  allocator reports failure rather than silently returning a misaligned or
  undersized block. ZOM differs by routing hosted allocator failures through
  `__zom_panic` and by using a non-null zero-size sentinel rather than relying
  on a null result for a zero-sized request.
- GNU libc aligned allocation (`aligned_alloc`, `posix_memalign`, `memalign`):
  libc provides mature alignment-aware allocation and reallocation primitives,
  but `aligned_alloc` requires the size to be a multiple of alignment and has
  portability gaps across deployment surfaces. ZOM copies the requirement that
  alignment is a nonzero power of two and keeps explicit metadata for dealloc
  and realloc layout validation, while avoiding `aligned_alloc` portability
  assumptions and storing the base pointer, size, alignment, and magic in a
  bounded header before the aligned user address.
- C11 `malloc`/`realloc`/`free`: the hosted implementation uses the host C
  allocator as storage but wraps it with checked size arithmetic, a metadata
  header, a zero-size sentinel, and panic-on-OOM behavior so callers never
  observe a null allocation for a nonzero request.

Common failure modes in these designs are alignment underflow, arithmetic
overflow when adding header slack, realloc losing prefix bytes or alignment,
and treating a foreign pointer as a live allocation. The contract below
addresses each with explicit preconditions, checked arithmetic, and a panic
boundary.

## Guide-Level Explanation

A hosted runtime caller or compiler-emitted object module calls the allocator
using the four C ABI entry points declared in `runtime/alloc.h`:

```c
void* __zom_heap_alloc(uint64_t size, uint64_t alignment);
void* __zom_heap_alloc_zeroed(uint64_t size, uint64_t alignment);
void* __zom_heap_realloc(void* pointer, uint64_t oldSize, uint64_t newSize,
                         uint64_t alignment);
void __zom_heap_dealloc(void* pointer, uint64_t size, uint64_t alignment);
```

A successful nonzero allocation returns a non-null pointer aligned to
`alignment`. A zero-size allocation returns the canonical non-null sentinel
`(void*)(uintptr_t)(0 - alignment)` and does not call the host allocator. The
sentinel must be released with the same size and alignment; it is never
dereferenced or passed to `free`.

A realloc preserves the common prefix `min(oldSize, newSize)` and the requested
alignment. A zero `newSize` releases a live allocation and returns the
canonical sentinel. A null pointer or sentinel with a nonzero `newSize`
allocates fresh storage.

Checkable argument errors (invalid alignment, size-arithmetic overflow,
misaligned live pointer, or layout mismatch on a pointer that satisfies the
caller precondition) and host allocation failure never return null; they
terminate through `__zom_panic` with the allocator's runtime message. The
caller contract requires realloc and dealloc pointers to be null, the canonical
sentinel for the requested alignment, or a live allocation produced by this ABI
with the exact recorded size and alignment. A foreign, interior, freed, or
otherwise non-live pointer violates the contract; the implementation validates
low-address, sentinel-shape, alignment, and readable metadata invariants before
touching host storage, but it cannot prove liveness of an arbitrary address
without dereferencing it, so the panic guarantee does not extend to an arbitrary
wild or forged pointer.

The compiler authenticates allocator declarations in LIR and verifies that the
emitted object module references only the authenticated runtime domain. The
hosted link plan reports the required runtime symbols after LLVM optimization,
projects them to the target's symbol-table spelling (`__zom_*` on ELF and
`___zom_*` on Mach-O), and requires the executable inspector to prove unique
executable definitions before publication.

## Reference-Level Design

### C11 Runtime ABI

The runtime archive exposes exactly these four hosted allocator symbols from
`runtime/alloc.h` and `runtime/alloc.c`:

```c
void* __zom_heap_alloc(uint64_t size, uint64_t alignment);
void* __zom_heap_alloc_zeroed(uint64_t size, uint64_t alignment);
void* __zom_heap_realloc(void* pointer, uint64_t oldSize, uint64_t newSize,
                         uint64_t alignment);
void __zom_heap_dealloc(void* pointer, uint64_t size, uint64_t alignment);
```

`__zom_heap_alloc` returns writable aligned storage. `__zom_heap_alloc_zeroed`
returns the same storage zero-initialized. `__zom_heap_realloc` preserves the
common prefix and alignment and handles null, sentinel, and zero-new-size
transitions. `__zom_heap_dealloc` releases a live allocation; null with zero
size is a no-op and a zero-size allocation must be the canonical sentinel for
`alignment`.

Alignment must be a nonzero power of two. Size and alignment arithmetic checks
for alignment slack, metadata header size, and the worst-case rounding budget
run before the host allocator is called. For over-aligned requests, the actual
address-alignment rounding of the returned block happens after `malloc` returns
its base pointer; an overflow during that rounding or sentinel-shape skip frees
the base pointer and panics. If a 32-bit host cannot represent a requested
64-bit size or alignment, the operation panics as an overflow rather than
truncating. Every checkable argument error (invalid alignment, arithmetic
overflow, misaligned live pointer, or layout mismatch for a pointer satisfying
the caller precondition) and host out-of-memory failure terminates through
`__zom_panic` with a `ZomPanicInfo` of kind `ZOM_PANIC_RUNTIME`; the allocator
never returns null for a nonzero request. The panic guarantee covers only these
checkable errors and does not promise a defined panic for an arbitrary wild or
forged pointer that violates the caller precondition.

The zero-size sentinel is `(void*)(uintptr_t)(0 - alignment)`. It is non-null,
aligned for every power-of-two alignment, distinct for each alignment, and is
never dereferenced or passed to `free`. On 32-bit 3G/1G user spaces the sentinel
values for tested alignments stay in the kernel range, so live user pointers are
not rejected by their top bit. The aligned user address computation skips any
aligned address whose two's-complement negation has sentinel shape.

### Hosted Thread And Build Requirements

The runtime archive is C11 with `C_EXTENSIONS OFF` and is compiled with
`-fno-sanitize=all` so a generated executable links an uninstrumented runtime
even when the compiler or tests use sanitizers.

Linux raw-clone runtime tasks have no TLS and are not hosted C threads. The
Linux task runtime tracks raw tasks through its intrusive TID registry and
spinlock, and every allocator entry point calls the hosted-thread guard before
any libc allocation. A call from a raw task is rejected with the runtime
message `zom: managed allocation is unavailable in a raw task` and terminates
through the runtime spawn abort exit status instead of entering libc. Hosted
threads initialized by the hosted C runtime pass the guard.

The runtime archive includes the allocator object on Linux x86-64/AArch64 and
macOS arm64/x86-64. The runtime C ABI test links the delivered archive and
startup object; runtime unit tests exercise normal, zeroed, sentinel, realloc,
alignment, layout, overflow, out-of-memory, and raw-task paths.

### LIR Authentication And Symbol Domain

The LIR structural verifier authenticates the closed runtime symbol set:
`__zom_panic`, `__zom_abort_panic`, `__zom_task_spawn`, `__zom_task_join`,
`__zom_heap_alloc`, `__zom_heap_alloc_zeroed`, `__zom_heap_realloc`,
`__zom_heap_dealloc`, `__zom_drop`, and `__zom_runtime_exit`. A runtime
declaration outside this set fails with `ExternSymbolNotInRuntimeDomain`.
Declarations in the C namespace cannot claim the `__zom_` prefix, and runtime
declarations cannot omit it.

The allocator signatures are exact, non-variadic LIR declarations. Sizes and
alignments are `i64` carriers, pointers are opaque address-space-zero pointer
carriers, and `__zom_heap_dealloc` returns unit:

| Symbol | LIR return carrier | LIR parameter carriers |
|---|---|---|
| `__zom_heap_alloc` | `pointer(0)` | `i64`, `i64` |
| `__zom_heap_alloc_zeroed` | `pointer(0)` | `i64`, `i64` |
| `__zom_heap_realloc` | `pointer(0)` | `pointer(0)`, `i64`, `i64`, `i64` |
| `__zom_heap_dealloc` | `unit` | `pointer(0)`, `i64`, `i64` |

A mismatched arity or carrier fails with `CarrierMismatch`. The RFC 0063/0064
`__zom_alloc` and `__zom_free` names remain unauthenticated and fail closed.

The verifier rejects every module-defined function symbol, under either
external or internal linkage, whose name starts with `__zom_`. It also restricts
function symbols to the safe ASCII spelling `[A-Za-z_][A-Za-z0-9_.]*`. Control
characters, NUL, whitespace, and other punctuation are rejected at the LIR
verification boundary so LLVM's pre-mangled `0x01` prefix handling cannot
project a definition into a reserved ELF or Mach-O runtime symbol. Function
symbols are non-empty and unique within a module.

### LLVM Required Symbols And Hosted Link Plan

The LLVM translator emits declarations from the verified LIR signatures,
verifies the module before and after optimization, and reports only runtime
declarations that remain used after optimization. It sorts the required symbol
names in ASCII order. A declaration whose uses were optimized away is not
required from the runtime archive; an optimized call that remains used is
reported.

`makeHostedExecutableLinkRequest` stages `entry.o`, `module.o`, and
`runtime.a`, projects the required runtime symbols to the target symbol-table
spelling (`__zom_*` on ELF, `___zom_*` on Mach-O), ensures
`__zom_runtime_exit` is included, sorts the resulting set in ASCII order, and
constructs the executable inspection profile and link request used by the
hosted publication path. No hardcoded allocator list exists in the link plan or
inspector.

### Executable Inspection On ELF And Mach-O

The inspector requires every recorded runtime symbol to be defined exactly
once, rejects any undefined symbol in the runtime reference domain, and accepts
only executable, file-backed definitions:

- ELF: the tracked definition must be an `STT_FUNC` symbol in an executable
  `SHT_PROGBITS` section with both `SHF_ALLOC` and `SHF_EXECINSTR`. The symbol
  range and ELF size must lie inside the section. The section's virtual range
  `[sh_addr, sh_addr + sh_size]` and file range
  `[sh_offset, sh_offset + sh_size]` must both lie inside one executable
  `PT_LOAD` (`PF_X`) segment's `[p_vaddr, p_vaddr + p_memsz]` and
  `[p_offset, p_offset + p_filesz]`, and must satisfy
  `sh_offset - p_offset == sh_addr - p_vaddr` with overflow-safe arithmetic.
  The symbol's virtual address and corresponding file bytes must also lie in
  that segment's file mapping.
- Mach-O: the tracked definition must be an `N_SECT` external symbol in a
  section with instruction attributes and regular section type. The symbol's
  virtual address must lie inside the section. The section's virtual range
  `[sect.addr, sect.addr + sect.size]` and file range
  `[sect.offset, sect.offset + sect.size]` must both lie inside the owning
  executable `LC_SEGMENT_64` (`VM_PROT_EXECUTE`) segment's
  `[seg.vmaddr, seg.vmaddr + seg.vmsize]` and
  `[seg.fileoff, seg.fileoff + seg.filesize]`, and must satisfy
  `sect.offset - seg.fileoff == sect.addr - seg.vmaddr` with overflow-safe
  arithmetic. The section file range must also fit inside the image.

All segment and section arithmetic uses checked subtraction and range helpers;
overflow in virtual ranges, file ranges, or program/section tables produces
`MalformedImage`. Format, machine, entry-symbol, interpreter, and required
runtime symbol failures map to the inspector's closed failure categories before
publication.

```mermaid
flowchart LR
    A["LIR function and ExternCall"] --> B["LirStructuralVerifier"]
    B --> C["LLVM translation and optimization"]
    C --> D["Hosted link plan required symbols"]
    D --> E["Executable inspector"]
    E --> F["Published executable"]
```

## Repository Impact

| Area | Paths | Owner |
|---|---|---|
| Runtime allocator and raw-task guard | `runtime/alloc.{h,c}`, `runtime/task/**`, `runtime/CMakeLists.txt` | `runtime-memory` |
| Linux raw-task boundary | `runtime/task/task-linux.c`, `runtime/task/trampoline-linux.S` | `concurrency` |
| LIR authentication and LLVM symbol reporting | `compiler/lir/verify/lir-verifier.{h,cc}`, `compiler/backend/llvm/llvm-translator.{h,cc}` | `ir-backend` |
| Design and ABI documentation | `docs/design/ir/runtime-allocator-abi.md`, `docs/design/ir/lir.md`, `docs/design/ir/llvm-backend-and-object-emission.md`, `docs/design/ir/task-runtime-abi.md` | `spec-audit` |
| Unit, publication, and runtime verification | `tests/unittests/runtime/**`, `tests/unittests/compiler/lir/**`, `tests/unittests/compiler/backend/**`, `tests/unittests/compiler/artifact/**` | `verification` |

## Security And Safety Impact

The allocator validates alignment, sentinel shape, low-address bounds, and
readable metadata layout before touching host storage. It never returns null
for a nonzero request and never passes a zero-size sentinel to `free`. The
caller contract still requires a valid pointer for realloc and dealloc;
validation cannot prove liveness of a foreign address without dereferencing it,
so a hostile caller can still violate the ABI with an arbitrary readable
address. Generated code is restricted to verified LIR declarations and cannot
claim the reserved runtime domain or escape it through target symbol
projection.

The executable inspector prevents a published image from satisfying required
runtime symbols with undefined imports, duplicate definitions, non-executable
data, out-of-bounds sections, or mismatched file/virtual mappings. This is a
defense-in-depth check over the linker's output, not a substitute for the
linker's own security boundary. The raw-task guard prevents libc allocation
from entering a Linux clone task without hosted TLS, where libc state would be
unsafe.

## Drawbacks And Risks

- The ABI has a larger call surface than a bare `malloc` because every call
  carries size and alignment and every dealloc records layout metadata. This is
  intentional for layout validation and alignment correctness.
- The zero-size sentinel is a non-null pointer with no live storage; callers
  must not dereference it or confuse it with an ordinary allocation. The
  runtime and tests cover the sentinel transitions explicitly.
- The metadata header increases allocation overhead and depends on the host
  allocator returning a base pointer with enough slack; checked arithmetic and
  header validation keep the failure mode deterministic.
- Rejecting all `__zom_` module definitions and restricting symbol spellings
  could require future compiler-generated names to follow the documented safe
  charset. That is preferable to ambiguous target-symbol projection.
- The inspector is a structural proof over ELF and Mach-O layouts. New object
  formats or unusual valid section arrangements must be admitted explicitly with
  tests rather than weakening the checks.

## Alternatives Considered

- Reuse RFC 0063/0064 `__zom_alloc(size)` and `__zom_free(ptr, size)`: rejected
  because the freestanding allocator has a different signature and memory
  model, and the two contracts would be indistinguishable to linkers and
  inspection.
- Return null on out-of-memory or invalid arguments: rejected because callers
  would need a second error channel and generated code could observe a null
  pointer for a nonzero request. Panicking through `__zom_panic` keeps the
  runtime failure boundary explicit.
- Use `aligned_alloc` directly: rejected because C11 requires size to be a
  multiple of alignment and the macOS deployment surface lacks it. The wrapper
  stores explicit metadata and computes an aligned user address with slack.
- Return null for zero-size requests: rejected because a non-null canonical
  sentinel preserves alignment identity and distinguishes zero-size allocations
  from failed allocations without calling the host allocator.
- Inspect only symbol names in the object image: rejected because a symbol can
  be undefined, duplicated, placed in data, or mapped at a mismatched file
  offset. The inspector proves section and segment placement and mapping
  correspondence.
- Allow arbitrary function symbol strings in LIR and rely on LLVM escaping:
  rejected because control-character prefixes can change target symbol
  projection and bypass reserved-domain checks.

## Compatibility And Rollout

This is a new runtime and compiler contract on the current pre-1.0 branch. It
adds the four `__zom_heap_*` entries to the runtime archive, LIR runtime
declaration authentication, LLVM required-symbol reporting, hosted link-plan
projection, and executable inspection. No released user API is changed, no
compatibility shim is introduced, and no source allocation syntax is enabled.

Rollout is staged with the existing runtime and backend test targets: build the
runtime archive and C ABI test, run allocator unit tests in sanitizer and
non-sanitizer configurations, run LIR and LLVM translation tests, then run the
hosted publication test and executable inspector tests on the host. The
lightweight RFC 0052 change record is replaced by this formal RFC draft; the
existing `__zom_alloc`/`__zom_free` reservations remain unchanged. Rollback is
a direct revert of the allocator runtime files, LIR runtime table entries,
hosted link-plan helper, inspector checks, tests, and documentation; no
persisted format or user source syntax depends on the new symbols.

## Documentation And Teaching Plan

Update `docs/design/ir/runtime-allocator-abi.md` with the exact four C11
signatures, alignment and sentinel rules, raw-task guard, C11 build flags, LIR
signature table, required-symbol projection, and ELF/Mach-O inspection rules.
Update `docs/design/ir/lir.md` with the safe function-symbol charset and
reserved domain, `docs/design/ir/llvm-backend-and-object-emission.md` with
required-symbol reporting, and `docs/design/ir/task-runtime-abi.md` with the
raw-task allocation rejection. Keep source `new`/`delete` documented as
fail-closed in Chapter 14 Memory Management and this RFC's non-goals. Reviewers
should read the C ABI header, LIR verifier, hosted link plan, and inspector
tests together as the complete teaching path.

## Operational Readiness

The runtime archive must build as C11 with `C_EXTENSIONS OFF` and
`-fno-sanitize=all` on Linux x86-64/AArch64 and macOS arm64/x86-64. The hosted
publication path requires the host toolchain discovery, runtime archive, entry
object, and executable inspector to agree on the target symbol spelling and
required symbol set. Linux raw-clone task tests require the runtime task
trampoline and TID registry to be present; platforms without the Linux raw-task
surface use the hosted-thread guard no-op path. No daemon, persistent service,
or background migration is introduced.

## Acceptance Criteria

- `runtime/alloc.h` and `runtime/alloc.c` expose and implement exactly the four
  `__zom_heap_*` C11 entries with checked alignment, size arithmetic, metadata
  layout, zero-size sentinel, realloc prefix preservation, panic-on-invalid,
  and panic-on-OOM behavior.
- Linux raw-clone allocation is rejected before libc allocation, and the
  runtime archive remains C11 with `C_EXTENSIONS OFF` and `-fno-sanitize=all`.
- LIR verification authenticates the closed runtime symbol set and exact
  allocator signatures, rejects module definitions in the `__zom_` domain, and
  restricts function symbols to `[A-Za-z_][A-Za-z0-9_.]*`.
- LLVM required-symbol reporting and `makeHostedExecutableLinkRequest` project
  required symbols to ELF/Mach-O spelling, include `__zom_runtime_exit`, and
  sort deterministically.
- Executable inspection proves unique definitions in executable, file-backed
  code with segment permission, bounds, and section file-offset to virtual
  address correspondence on ELF and Mach-O, with positive and negative tests.
- All runtime, LIR, LLVM translation, executable inspector, linker invocation,
  and hosted publication tests pass, including non-ASan OOM coverage and source
  `new`/`delete`/extern `__zom_` rejection checks.
- Required repository gates pass on the frozen commit, and RFC 0068 is indexed
  as `DRAFT` with empty `approvers` until formal review.

## Implementation Plan

1. Deliver the hosted allocator implementation in `runtime/alloc.{h,c}` and
   wire it into the runtime archive with the Linux raw-task guard and C11 build
   flags.
2. Add runtime unit tests and the runtime C ABI test, including sanitizer and
   non-sanitizer OOM coverage and raw-task rejection.
3. Authenticate the closed runtime symbol set and exact allocator signatures in
   the LIR verifier, and restrict function symbol spellings to the safe ASCII
   charset with reserved-domain rejection.
4. Propagate required runtime symbols after LLVM optimization and add
   `makeHostedExecutableLinkRequest` projection, sorting, and required
   `__zom_runtime_exit` handling.
5. Harden executable inspection for ELF and Mach-O executable sections,
   segments, file bounds, overflow safety, and file-offset to virtual-address
   correspondence.
6. Add regression tests for runtime behavior, LIR charset and projection, LLVM
   ELF/Mach-O symbol projection, inspector mapping, linker fixture publication,
   and source-level fail-closed behavior.
7. Update the IR design documentation and formal RFC index, replace the
   lightweight tracked-change record with this RFC draft, and run the complete
   repository gate set on the frozen commit.

## Test Plan

- Build: configure and build the sanitizer preset and the affected targets;
  also build a non-ASan Debug `alloc-test` target.
- Unit tests: run `alloc-test` (sanitizer and non-ASan OOM path),
  `runtime-c-abi-test`, `lir-verifier-test`, `llvm-translation-test`,
  `publication-executable-inspector-test`, `link-invoke-linker-test`, and
  `allocator-publication-test`.
- Source rejection checks: run the existing conformance expectations for
  `new` (`ZOM3002`), `delete` (`ZOM2056`), and extern `__zom_` (`ZOM4127`), plus
  the signature-facts source test for runtime-domain extern declarations.
- Conformance and generated files: run `python3 scripts/check-rfc.py` and the
  build-free repository lint suite; no generated source tables are changed.
- Format and hygiene: run `scripts/check-format.py`,
  `scripts/check-english-only.py --check`, `scripts/check-diff-hygiene.py
  --check`, `scripts/check-no-internal-versioning.py --check`,
  `scripts/check-std-usage.py --check`, `scripts/check-clang-tidy.py`, and
  `scripts/run-repo-lint.sh` on the frozen commit.

## Open Questions

- Source-level heap allocation syntax, ownership, and drop semantics remain a
  separate future RFC and are intentionally not part of this draft.
- Formal review must assign discussion, decision, and implementation tracking
  links before this RFC can move from `DRAFT` to `REVIEW`.

## Status History

| Date | Status | Notes |
|---|---|---|
| 2026-12-22 | DRAFT | Initial formal RFC draft for the hosted heap allocator ABI and executable verification; approvers intentionally empty. |
