# LLVM Backend and Object Emission

Updated: 2026-12-05

| Field | Value |
|---|---|
| Authority | Non-normative compiler implementation guide |
| Governing decisions | [RFC 0016](../../rfc/0016-context-bound-target-registry-verification.md), [RFC 0021](../../rfc/0021-target-aware-lir-and-llvm-translation.md), [RFC 0043](../../rfc/0043-platform-link-and-executable-publication.md) |
| Implementation | [LLVM translator](../../../compiler/backend/llvm/llvm-translator.cc), [CLI driver](../../../tools/zomc/zomc-native.cc), [link and publication](../../../compiler/ir/) |
| Native verification | `llvm-translation-test`, `object-emission-cli`, `native-run-cli`, `native-backend-cli` |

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
LLVM installation and its X86 and AArch64 components. Only
`llvm-translator.cc` includes LLVM headers. The public translator uses Pimpl
and the backend target scopes LLVM-specific flags to itself.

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

LIR module declarations carry the fixed-arity C ABI used by `ExternCall`.
The LLVM boundary admits scalar and supported integer/pointer aggregate
carriers for SysV AMD64 and AAPCS64. It rejects unsupported C ABI shapes and
layouts owned by another module. Module-local calls and indirect calls use
the compiler's internal convention. An entry adapter gives
`zom.module_init` a fixed nullary `i32` result for the runtime.

`zomc compile --emit=binary` writes the object for the selected target,
including cross-target objects. `zomc run` requires a verified target and
matching host execution profile. It discovers the platform linker and
declared default libraries, stages the module, entry object, and C runtime
archive inside a private temporary directory, and calls `artifact::linkAndPublish`.
The executable inspector checks the produced format, architecture, entry and
runtime references before manifest-last publication. Subprocess execution
returns the program's exit status after temporary directory cleanup.

Linux freestanding links use a static ELF executable with PIC input objects.
This permits the native linker to resolve vtable pointers without a dynamic
loader or a runtime relocation pass. Mach-O links use the system dynamic
loader and the SDK's libSystem stub. The native runtime assets are staged and
installed relative to the compiler's executable directory. The CTest native
integration invokes the installed compiler, checks AArch64 object headers with
`llvm-readobj`, and exercises both cleanup outcomes.

General entry-point selection, unrestricted source FFI and complete target ABI
coverage remain open. Host-native test results depend on the platform on
which the tests run.
