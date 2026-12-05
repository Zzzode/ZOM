# Ownership Facts And Executable MIR

Updated: 2026-12-05

## Authority And Status

| Field | Value |
|---|---|
| Authority | Non-normative compiler implementation guide |
| Coverage | Partial production ownership rail over the admitted Built MIR subset |
| Governing decisions | [RFC 0007](../../rfc/0007-borrow-lifetime-ownership-checker.md), [RFC 0013](../../rfc/0013-ownership-analysis-integration-boundary.md), [RFC 0010](../../rfc/0010-intermediate-representation-pipeline.md), [RFC 0050](../../rfc/0050-cross-stage-ir-revision-identity-scope.md) |
| Production implementation | [Ownership analysis](../../../compiler/ownership/) |
| Session integration | [CompilerSession](../../../compiler/driver/session/compiler-session.cc) |
| Native verification | [Ownership tests](../../../tests/unittests/compiler/ownership/) |

RFCs 0007 and 0013 are IMPLEMENTING. The ownership rail runs in
`checkSources()` over admitted Built MIR bodies. It supports reducible
control flow, scalar and admitted aggregate bodies, and a bounded
borrow and reborrow surface.

## Role In The Pipeline

```mermaid
flowchart TD
    M["VerifiedBuiltMir"] --> OB["EventOverlayBuilder"]
    OB --> OV["EventOverlayVerifier"]
    OV --> F["Ownership fact builders"]
    F --> S["InputVerifier and verifyOwnershipStructure"]
    S --> FIN["Ownership finalizer"]
    M --> FIN
    OV --> FIN
    FIN --> C["ownership::CheckedMir"]
    C --> D["DropElaborator"]
    D --> CO["CoroutineElaborator"]
    CO --> EV["ExecutableMirVerifier"]
    EV --> X["VerifiedExecutableMir"]
```

The rail operates over the Built MIR control-flow graph. The session stages
the overlay, facts, finalization, drop elaboration, coroutine elaboration, and
executable MIR verification in the checker and IR publication transaction.
Any rejected stage prevents the staged transaction from publishing.

`getOwnershipCheckedMirModules()` and `getVerifiedExecutableMirModules()`
expose the committed products in dependency order. The native backend reads
the owned Built MIR through `CheckedMir`.
[LLVM backend and object emission](llvm-backend-and-object-emission.md)

## Fact Construction And Validation

The overlay builder projects operations, sources, receiver activations,
marker decisions, drop plans, unsafe occurrences, and cast routes.
`EventOverlayVerifier` checks ownership of function bodies and slots,
source bindings, event and type references, and the local structure of
activation, drop, unsafe, and cast records. Its verified overlay owns a
process-local identity token. Fact builders retain the same token for
lineage checks. The token has no byte encoding or digest.

The independent analysis builders each run once and publish immutable
move paths, flow, initialization, loans, reference definitions, reborrow
regions and states, resources, capture, region membership, escape, and
outlives facts. `InputVerifier` checks the common Built MIR, overlay, and
borrow-evidence lineage. Its `verifyOwnershipStructure` check indexes
MIR functions, places, events, and points, then checks references against
those indexes. The work is linear in the total size of the supplied
inventories, including projections, edges, references, and causes.
The pass makes no second derivation and the immutable facts have no
serialized frame or SHA-256 revision.

Source checks for use-after-move and for conflicting loans, moving out of a
borrow, and returning a reference to a local binding still run on the
production path. They derive source diagnostic facts and project them
through the existing diagnostic pipeline. `Finalizer` checks the exact
overlay lineage and the live borrow-evidence capability before constructing
`CheckedMir` over the three owned products.

## Persistence And Verification

Cross-module borrow evidence uses the root-only borrow signature summary in
the persisted `ModuleInterface` and the live session repository capability.
External interface and package data retain canonical codecs and SHA-256
verification. The executable publication and recovery layer also keeps its
persistent integrity checks.

Ownership differential tests compare production analysis facts against an
independent test oracle. Native overlay tests exercise malformed input and
fail-closed publication. The default sanitizer suite also covers resource
transfers, reducible flow, reference origins, region membership and outlives,
and the executable MIR successor chain. Lit and FileCheck pin the source
diagnostic behavior. The ownership determinism gate compares compiler output
across workers and processes.

## Known Gaps

- General region liveness, reference and loan completeness, escape and
  capture boundaries, and full marker, linear, and unsafe typestate remain
  under implementation.
- Store and closure escape checks need an admitted destination region and
  complete membership and outlives data. Full proof-to-borrow-input
  agreement also remains an RFC 0013 requirement.
- Drop elaboration covers admitted resource and return/consuming-call
  shapes. Coroutine elaboration admits no suspendable bodies.
- The terminal executable MIR wrapper is verified before publication.
  Its general native backend consumer remains open under RFC 0021.
