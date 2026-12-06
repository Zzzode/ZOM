# Target Registry And Toolchain Discovery

Updated: 2026-12-05

## Authority And Status

| Field | Value |
|---|---|
| Authority | Non-normative compiler implementation guide |
| Coverage | Verified target selection, LLVM target binding, and explicit toolchain discovery |
| Governing decisions | [RFC 0016](../../rfc/0016-context-bound-target-registry-verification.md) (IMPLEMENTING) |
| Production implementation | [`compiler/target/`](../../../compiler/target/) and [`compiler/artifact/target/`](../../../compiler/artifact/target/) |
| Native verification | [`tests/unittests/compiler/target/`](../../../tests/unittests/compiler/target/) and [`tests/unittests/compiler/artifact/target/`](../../../tests/unittests/compiler/artifact/target/) |

## Role In The Pipeline

Target registry verification provides the authoritative, content-revision-bound
description of target triples, data layouts, and code-generation capability
sets used by target-aware lowering and LLVM translation. Toolchain discovery resolves one hermetic `ToolchainClosure` (sysroot,
linker, CRT objects, default libraries) for linking. Host
execution profile logic decides whether a discovered artifact is runnable on
the current host.

```mermaid
flowchart LR
    A["Canonical target selection input"] --> R["Target registry verifier"]
    R --> S["VerifiedTargetSelection / TargetSpecId / registry revision"]
    S --> D["ToolchainClosure discovery"]
    D --> L["VerifiedLinkPlan for zomc run"]
    S --> CG["LLVM TargetMachine"]
```

## Representation

- `target-registry.{h,cc}`: canonical target spec framing over
  `zom.target-spec`, registry revision over `zom.target-registry`, and the
  feature-boundary registry; spec IDs and revisions are SHA-256 digests over
  canonically framed records and are recomputed by the independent registry
  verifier.
- `toolchain-discovery.{h,cc}`: hermetic closure resolution without ambient
  environment leakage; the discovered closure feeds the RFC 0043 link plan.
- `host-execution-profile.{h,cc}`: host-compatibility classification for
  linked executables, used to gate `zomc run` rather than attempting
  cross-architecture execution.

## Production Profile

The registry, discovery, and host-profile logic have live builders,
independent verifiers, and native tests, and package/module resolution
queries verified host and target selections through the session. The actual
LLVM translator reads the verified target triple, CPU, features and data layout.
The CLI selects canonical GNU ld or LLD on Linux. On macOS it asks the system
`xcrun` for the Apple linker and macOS SDK stub, then names both under one
verified discovery root. Discovery hashes the selected inputs. The verified
link plan and executable inspection use the selected format and architecture.


## Verified Guarantees

- Every registered target spec and the registry itself is bound by a
  recomputed canonical revision; mismatched or unknown triples fail closed.
- Discovery rejects ambient probes and binds the exact closure with its
  digest, so dev and CI cannot silently diverge; the pinned LLVM 22.1.8
  provisioning is lock-checked.
- Discovery fixtures and the registry oracle tests pin the canonical bytes
  (including the RFC 0010 target-spec and registry hex oracles).

## Identity, Lineage, And Determinism

Target identity is context-bound and content-addressed over canonical framed
records; it never derives from host paths or pointer values. The eventual
binding into a `VerifiedTargetMachine` (RFC 0021) must carry the spec ID,
registry revision, and capability revision; that binding is not implemented.

## Inspection And Native Verification

- `target-registry-test.cc` pins the fixed RFC 0010 oracle plus discovery and
  rejection fixtures;
- `toolchain-discovery-test.cc` covers closure resolution and fail-closed
  discovery;
- `host-execution-profile-test.cc` pins compatibility classification;
- `scripts/check-llvm-lock.py` verifies provisioning consistency.

## Known Gaps

- General sysroot configuration and features beyond the built-in target profiles.
- Capability-set driven legalization in LIR is absent (see [lir.md](lir.md)).
