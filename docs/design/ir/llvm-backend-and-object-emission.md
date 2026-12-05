# LLVM Backend And Object Emission

Updated: 2026-12-05

## Authority And Status

| Field | Value |
|---|---|
| Authority | Non-normative compiler implementation guide |
| Coverage | Minimal verified native slice; production execution is Linux x86-64 only |
| Governing decisions | [RFC 0016](../../rfc/0016-context-bound-target-registry-verification.md), [RFC 0021](../../rfc/0021-target-aware-lir-and-llvm-translation.md), [RFC 0043](../../rfc/0043-platform-link-and-executable-publication.md) (all IMPLEMENTING) |
| Production implementation | [`compiler/backend/llvm/`](../../../compiler/backend/llvm/), [`compiler/ir/{link,publication,target}/`](../../../compiler/ir/) |
| Driver | [`utils/zomc/zomc.cc`](../../../utils/zomc/zomc.cc) |
| Native verification | `native-execution-cli` and `native-run-cli` in [`tests/CMakeLists.txt`](../../../tests/CMakeLists.txt), object-emission corpus |

The LLVM 22.1.8 backend provides verified object emission, hermetic
linking, recoverable publication, and Linux x86-64 execution for admitted
programs. Compiler stages and native tests cover the current production path.

## Role In The Pipeline

```mermaid
flowchart LR
    M["Ownership-checked Built MIR"] --> L["MirToLirLowering::lowerModule"]
    L --> S["LirStructuralVerifier"]
    S --> T["LlvmTranslator::translate"]
    T --> V["llvm::verifyModule mandatory before object emission"]
    V --> O["Relocatable ELF object"]
    O --> LP["VerifiedLinkPlan / ToolchainClosure"]
    LP --> EX["Executable inspection (D5)"]
    EX --> PB["Recoverable publication (D1)"]
    PB --> RN["Subprocess run on Linux x86-64"]
```

## Representation

- `LlvmTranslator` is the only translation unit permitted to include LLVM
  headers (Pimpl isolation, built under `ZOM_ENABLE_LLVM_BACKEND`).
- `LlvmTranslationResult::success` retains the verified textual LLVM IR and
  the emitted object bytes; failure carries diagnostic text and publishes
  nothing.
- Translation uses opaque pointers and emits every parameter/local as an
  entry-block alloca with loads and stores. Integer predicates account for
  signedness. Floating-point inequality uses unordered comparison, which
  treats a NaN operand as unequal. Functions carry their LIR linkage.
- The runtime entry [`runtime/entry-linux-x86_64.S`](../../../runtime/entry-linux-x86_64.S)
  provides `_start`, calls `zom.module_init`, and exits with the returned
  integer through the direct syscall path; the produced programs are
  freestanding (direct linker invocation with the runtime entry, no CRT or
  libc startup).

## Production Profile

- Translation consumes a structurally verified LIR module. It emits functions,
  blocks, slot operations, intra-module calls, indirect calls, and admitted
  runtime externs. The native entry returns an integer process value.
- object emission uses the LLVM legacy pass manager file-emission path after
  mandatory verification;
- `zomc compile --emit=binary` reaches the object path; `zomc run` links
  through `ir::linkAndPublish`, runs the D5 executable inspector, publishes
  with the D1 manifest-last transaction, and launches the artifact as a
  subprocess on Linux x86-64 (the end-to-end test asserts the returned exit
  code);
- the link is hermetic per RFC 0043: empty linker environment, no shell, the
  verified toolchain closure and transaction root, no-follow and link-count
  invariants on the output, and bounded ELF/Mach-O inspection.

Mach-O emission inspection exists in tests; Mach-O execution, AArch64 entry
objects, cross-target run rejection policy, and general entry-point selection
remain later slices. Execution availability on the host is additionally
toolchain-dependent (the pinned LLVM 22.1.8 must be built against a compatible
host glibc).

## Verified Guarantees

- `llvm::verifyModule` runs on every translation and object emission is
  blocked on failure.
- Link plan, toolchain closure, executable inspection, and publication each
  have independent verification described in
  [link-publication-transaction.md](link-publication-transaction.md).
- Native CLI tests execute the linked Linux x86-64 artifact and assert the
  expected process result; object-emission integration tests pin accepted and
  rejected shapes.

The [LIR structural verifier](lir.md) checks the input module.
LLVM independently verifies the translated LLVM IR before emission.

## Identity, Lineage, And Determinism

The CLI passes ownership-checked Built MIR, the selected target specification,
and verified generic instances to module lowering. The current object emitter
uses the LLVM host target machine. Link preparation consumes the selected
toolchain closure and publication verifies the native artifact before execution.

## Inspection And Native Verification

- `native-execution-cli`: fail-closed behavior without the backend enabled and
  scalar execution with it enabled;
- `native-run-cli`: end-to-end compile, link, inspect, publish, run;
- translator unit tests and the object-emission fixture suite cover accepted
  and fail-closed shapes;
- `scripts/check-llvm-lock.py` and the provisioning gate pin the LLVM source
  and discovery; LLVM include isolation runs in the build-free `repo-lint`
  job (`scripts/run-repo-lint.sh`).

## Known Gaps

- Session-owned LIR publication, executable-MIR consumption, target-bound
  object emission, and dedicated LIR, LLVM IR, and object emit selections.
- General platform ABI classification, aggregate legalization, and general
  entry-point semantics.
- AArch64 entry/execution and Mach-O execution.

- DWARF debug info is absent (RFC 0045 is accepted but unimplemented).
