# LLVM Backend and Object Emission

Updated: 2026-12-22

| Field | Value |
|---|---|
| Authority | Non-normative compiler implementation guide |
| Governing decisions | [RFC 0016](../../rfc/0016-context-bound-target-registry-verification.md), [RFC 0021](../../rfc/0021-target-aware-lir-and-llvm-translation.md), [RFC 0043](../../rfc/0043-platform-link-and-executable-publication.md) |
| Implementation | [LLVM translator](../../../compiler/backend/llvm/llvm-translator.cc), [C ABI classifier and call emitter](../../../compiler/backend/llvm/llvm-c-abi.cc), [CLI driver](../../../tools/zomc/zomc-native.cc), [link and publication](../../../compiler/ir/) |
| Native verification | `llvm-translation-test` (including `llvm-fat-pointer-test.cc`, `llvm-pointer-lowering-test.cc`, and the managed allocator fixture), `allocator-publication-test`, `object-emission-cli`, `native-run-cli`, `native-backend-cli` |

## Production pipeline

```mermaid
flowchart LR
    M["Ownership-checked MIR"] --> L["LIR lowering and structural verification"]
    T["VerifiedTargetSelection"] --> B["LLVM TargetMachine"]
    L --> B
    B --> V["Verification and optimization"]
    V --> O["Relocatable ELF or Mach-O"]
    O --> C["Verified link plan and runtime archive"]
    C --> P["Inspect and publish"]
    P --> R["Execute on a matching host"]
```

The optional backend uses LLVM 22.1.8. The build verifies the provisioned
LLVM installation and its X86 and AArch64 components. LLVM headers are confined
to the `backend_llvm` target: `llvm-translator.cc` and `llvm-c-abi.cc` share
the internal `llvm-c-abi-internal.h` interface and `llvm-abi-support.hpp`
include surface, and no public or frontend header exposes an LLVM type. The
public translator uses Pimpl and the backend target scopes LLVM-specific flags
and `-fno-rtti` to itself.

`LlvmTranslator::translate` takes the module, a verified target, and an
optimization level. The target supplies the triple, CPU, enabled and disabled
features, and data layout. The translator verifies the layout against the
selected target machine and emits position-independent code for X86-64 and
AArch64. Signed integer operations and unordered floating-point inequality
preserve the LIR operation semantics.

Dense LIR slot ordinals index entry-block allocations in constant time. The
LLVM New Pass Manager promotes eligible allocations to SSA (static single
assignment) even at `-O 0`. Levels `-O 1`, `-O 2`, and `-O 3` also run the
corresponding LLVM optimization pipelines. LLVM independently verifies the
module before and after optimization. The verified module can then emit object
bytes through LLVM's target file-emission API.

## Calling conventions and execution

LIR module declarations carry the C ABI used by `ExternCall`, including
narrow-integer signedness and an explicit variadic flag. `llvm-c-abi.cc`
implements target C ABI classification, register packing and unpacking, and
external call emission for SysV AMD64 (`x86_64` Linux and macOS) and AAPCS64
(`aarch64` Linux and macOS). It rejects unsupported C ABI shapes, non-zero
address-space pointers, and layouts owned by another module.

SysV AMD64 classifies natural-layout aggregates of at most 16 bytes into one or
two eightbytes with `NO_CLASS`, `SSE`, and `INTEGER` classes; `INTEGER`
overrides `SSE`. It tracks six general-purpose registers (one reserved by
`sret`) and eight SSE registers. An aggregate whose required registers do not
remain falls back as a whole to an 8-byte-aligned `byval` without consuming
partial registers. SSE eightbytes map to `float`, `<2 x float>`, or `double`;
integer eightbytes map to `i64` or the trailing `iN` word, with floating-point
fields moved through bit casts and padding zero-filled. Two-eightbyte returns
use a literal struct and argument pairs split into two physical parameters.

AAPCS64 recognizes homogeneous floating-point aggregates of one to four
identical `f32` or `f64` leaves with no internal padding, including nested
homogeneous structs, and passes them directly as `[N x float]` or
`[N x double]`. Other aggregates of at most 16 bytes pack into one or two `i64`
words; larger non-HFA aggregates use `CopyPointer` arguments and `sret`
returns.

SysV AMD64 and Darwin AArch64 attach `signext` for signed narrow integers and
`zeroext` for unsigned narrow integers and `i1` to fixed parameters and results
at both the declaration and call site; Linux AArch64 keeps the base AAPCS64
convention without extra extension attributes. Variadic calls use
`isVarArg = true`, apply ISO C default argument promotions (`sext`/`zext` narrow
integers to `i32`, `bool` to `i32`, `f32` to `double`), classify variadic
aggregates with the target rules, and build per-position call attributes so
variadic `byval` and alignment attributes are preserved. Runtime variadic
declarations and declarations without a fixed parameter are rejected by the
LIR structural verifier.

Module-local calls and indirect calls use the compiler's internal convention.
An entry adapter gives `zom.module_init` the hosted runtime ABI
`i32(i32, ptr, ptr)`: a zero-argument entry is called with no arguments and its
integer result is extended or truncated to `i32`; a three-argument entry
forwards `argc`, `argv`, and `envp` and converts a non-`i32` integer result. An
already three-argument `i32` entry is left unchanged.

Phase F3 slice and existential fat pointers translate as their two-word literal
aggregate carriers, including as function parameters, returns, locals, and
aggregate fields. `BoundsCheck` statements translate to a pointer-width unsigned compare
with the recorded predicate, a `index.ok` continuation and `index.fail` trap
block containing `llvm.trap` followed by `unreachable`; the same guard shape
lowers dynamic slice indexing and inclusive subslice checks. Zero-sized erasure
data globals, aggregate constants, and null pointer constants emit literal
private constant globals and pointer constants inside the verified module.
`llvm-fat-pointer-test.cc` checks four-target verified object emission, the
emitted check IR, and host O0/O2 linking, execution, and out-of-bounds traps.

Phase F4 translates the `PointerAttributes` records on module-defined function
parameters and returns into LLVM attributes: `nonnull`, `align N` from the
referent ABI alignment, and `dereferenceable(size)` for a non-zero-sized
referent. A zero-sized referent emits only `nonnull` and `align 1` (never
`dereferenceable(0)`). Raw pointers, `str`, null, and function pointers have
empty records and emit no pointer attributes; `noalias` is never emitted.
Attributes are attached to the created `llvm::Function` arguments and return,
while `ExternalSymbol` C declarations built by `llvm-c-abi.cc` never receive
them. Pointer `Compare` statements use `icmp eq/ne` for equality and
`icmp ult/ule/ugt/uge` for ordering; the translator rejects a signed ordering
predicate on a pointer type as defense in depth. `llvm-pointer-lowering-test.cc`
asserts the attribute and predicate IR across x86-64/AArch64 ELF and Mach-O and
links `pointer-lowering-fixture.c` at O0 and O2 to execute safe-reference
read/write/identity, raw and double-pointer dereference, a self-referential
linked list sum and in-place rewrite, null and unsigned-greater-than-null
judgment, alias-safe pair rebuilding, a non-null zero-sized reference address,
and destructor-before-write overwrite ordering.

The translator returns the sorted set of runtime ABI symbols referenced by the
optimized module, derived only from the authenticated LIR runtime declarations.
`makeHostedExecutableLinkRequest` in the artifact library builds the hosted link
request and inspection profile from that set, ensuring `__zom_runtime_exit` is
included and using the target's raw spelling (`__zom_*` on ELF, `___zom_*` on
Mach-O). The executable inspector requires every recorded runtime symbol to be
a function definition inside an executable code section with its value and size
inside the section bounds. The managed heap allocator ABI therefore flows
through the same declaration, required-symbol, and executable-inspection path as
panic and task runtime entries; see
[Managed Allocator Runtime ABI](runtime-allocator-abi.md).

`zomc compile --emit=binary` writes the object for the selected target,
including cross-target objects. `zomc run` requires a verified target and
matching host execution profile. It discovers the platform linker, CRT
objects, default libraries, program interpreter, and linker support files,
stages the module, entry object, and C runtime archive inside a private
temporary directory, and calls `artifact::linkAndPublish`. The executable
inspector checks the produced format, architecture, entry, runtime references,
and ELF `PT_INTERP` against the verified interpreter path before manifest-last
publication. Program arguments after `--` are forwarded to the published
executable, including literal `--` and option-like tokens, its inherited
environment is passed through unchanged, its stdout and stderr are forwarded
directly to the compiler's descriptors without capture truncation or
reordering (including when the caller merges stderr into stdout), and its exit
status becomes the `zomc run` status. The program's stdin remains `/dev/null`.
Compile and link subprocesses keep the strictly empty environment and bounded
output capture.

The runtime entry object is a real C `main(int argc, char** argv, char** envp)`
compiled from `runtime/entry.c`. It forwards `argc`, `argv`, and `envp` to
`zom.module_init(i32, ptr, ptr) -> i32` and exits through the runtime exit path,
which calls libc `exit`. On Linux the closure uses the host root sysroot with
the platform CRT startup (`Scrt1.o`, `crti.o`), finalization (`crtn.o`), and
`libc.so.6` records plus the canonical dynamic linker record; the ELF driver
receives `-pie` and an explicit `--dynamic-linker` naming that verified path,
and the entry symbol is the CRT `_start`. The Linux runtime is hosted: libc
supplies `memcpy`/`memmove`/`memset`, `exit`, and `abort`, while task spawning
keeps its raw clone/futex implementation. On macOS the driver is the verified
Apple `ld` snapshot with its `@rpath` dylib dependencies staged under `lib/`,
linked against the SDK's verified `libSystem.tbd`; dyld enters the real C
`main` directly with `argc`, `argv`, and `envp`. The native runtime assets are
staged and installed relative to the compiler's executable directory. The
CTest native integration invokes the installed compiler, checks AArch64 object
headers with `llvm-readobj`, runs `native-hosted-cli` over libc calls, argument
order, empty arguments, literal `--` and option-like arguments, controlled
environment values and missing values, dual streams larger than 1 MiB,
merged-stream write ordering, exit status, negative entry cases in either
function order, and object-only emission at `-O0` and `-O2`, and exercises both
cleanup outcomes.

Entry points are zero-argument functions or the exact hosted
`main(argc: i32, argv: *const *const u8, envp: *const *const u8)` signature;
other parameterized entries remain object-emission-only. Unrestricted source
FFI, dynamic array values (`T[]`), multi-behavior or open generic `dyn` types,
non-zero-address-space pointers, non-64-bit little-endian targets, runtime
variadic declarations, and `extern "C"` declarations whose parameters or result
directly or recursively contain slice, dynamic array, or existential fat
pointers or safe references remain fail-closed. Raw pointers and raw-pointer
chains, including struct pointers and double pointers, remain admitted.
Host-native test results depend on the platform on which the tests run.
