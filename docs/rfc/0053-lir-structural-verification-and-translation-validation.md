---
rfc: 53
title: LIR Structural Verification
type: compiler
status: DRAFT
author: ZOM Compiler Team
review-manager: rfc
required-owners: [rfc, ir-backend, verification]
approvers: []
created: 2026-09-18
updated: 2026-12-26
area: compiler
requires: [10, 21, 47]
supersedes: []
superseded-by: []
discussion: TBD
decision: TBD
implementation: TBD
tracking-issue: TBD
---

# RFC 0053: LIR Structural Verification

## Summary

Validate each target-aware LIR module before LLVM translation. The native
emitter routes a structural finding to the compiler incident rail and stops
before writing object bytes. LLVM independently verifies its own IR.

## Motivation

LIR uses dense module, block, and slot indices and carries explicit scalar
types. A lowering mistake can produce an invalid branch target, use of an
undeclared slot, or a call that disagrees with its callee. An independent
structural check pinpoints these defects at the LIR boundary, before LLVM
constructs an object.

## Goals

- Check LIR shape, reference closure, and carrier compatibility at the emitter.
- Preserve the fail-closed internal incident path.
- Exercise lowering semantics through native execution, object emission,
  and production-pipeline tests.

## Non-Goals

- Translation equivalence proofs or a reference interpreter, which RFC 0071
  owns as Layer 3; this RFC keeps structural verification only.
- A persistent LIR artifact, new wire format, or session-published capability.
- Extending ABI support or the set of source constructs selected for lowering.

## Prior Art

LLVM's IR verifier checks operand and result types, reference legality, and
control-flow invariants of the module it receives. Cranelift's verifier
checks the functions it receives before code generation. The LIR verifier
applies the same boundary to ZOM's closed slot and terminator algebra.
[LLVM verifier source](https://llvm.org/docs/doxygen/Verifier_8cpp_source.html)
and [Cranelift verifier documentation](https://docs.rs/cranelift-codegen/latest/cranelift_codegen/verifier/index.html)
describe those checks.

## Guide-Level Explanation

A branch can target a block only within its own function. A direct call
selects a declared function by index and supplies operands with the declared
arity and carriers. Runtime calls use the external call terminator and its
symbol, carrier, and continuation contract. Each of these checks uses the
lowered module directly.

## Reference-Level Design

`LirStructuralVerifier::verify` in `compiler/lir/verify/lir-verifier.cc`
checks the following properties.

- Unique nonempty function symbols and compatible return carriers.
- Dense block identities, valid local successor indices, and reachability
  from the entry block.
- Dense parameter and local slot ranges and valid references to those slots.
- Operand and result carriers for unsigned and signed operations, aggregate
  bundles, returns, and conditions.
- Callee index, argument count and carriers, continuation, and destination
  for calls. `ExternCall` checks the runtime symbol, explicit ABI carriers,
  and continuation. The LLVM translator separately checks its ABI use.

The verifier inspects each function and its represented operations. Control
flow traversal visits each block and successor. A deterministic first
finding records the structural fault and its location.

The CLI projects the finding through `IrFailurePhase::LirVerification` and
stops emission. The test fault injection uses that same projection. On
success the LLVM translator runs `llvm::verifyModule` before object
emission. Package caches, persisted module interfaces, and executable
publication use their boundary codecs and SHA-256 under their own contracts.

## Repository Impact

| Area | Paths | Owner |
|---|---|---|
| RFC and decision record | `docs/rfc/` | rfc |
| Verification and emission | `compiler/lir/verify/`, `utils/zomc/` | ir-backend |
| Native tests and wiring inventory | `tests/unittests/compiler/lir/`, `tests/integration/`, `scripts/check-lir-verification-gate.py` | verification |

## Security And Safety Impact

Malformed in-process IR fails closed before object emission. The check
performs no cryptographic work on successful verification.

## Drawbacks And Risks

Well-formed LIR can encode the wrong operations. Structural verification
does not establish behavioral equivalence. Native execution and object
emission tests exercise the semantics of the admitted production paths.

## Alternatives Considered

LLVM verification covers LLVM IR downstream of LIR. Validating each
representation at its own boundary gives the emitter earlier, localized
findings. Semantic differential testing remains applicable to lowering
behavior and is defined separately by RFC 0071 Layer 3, which keeps the
structural failure contract here unchanged.

## Compatibility And Rollout

Source behavior and the persisted executable publication contract are
unchanged. All native emission and execution paths use the common check.

## Documentation And Teaching Plan

The LIR implementation guide documents the verifier, incident projection,
and executable evidence.

## Operational Readiness

The object-emission incident fixture checks a nonzero exit, a rendered
compiler incident, and the absence of a published object. The repository
inventory verifies the order of the production call sites.

## Acceptance Criteria

- Every native emission reaches the structural verifier before LLVM.
- A structural fault projects an incident and aborts object emission.
- LIR, LLVM, and native execution tests pass.

## Implementation Plan

1. Maintain construct-level checks in the structural verifier.
2. Run the verifier and project failure in the common native emitter.
3. Exercise the verifier and the production CLI through their native suites.

## Test Plan

- `lir-verifier-test` covers structural admission and negative cases.
- `lir-verification-failure-test` covers incident projection.
- The LLVM suite, `object-emission-cli`, and `native-execution-cli` exercise
  production lowering and emission.
- `scripts/check-lir-verification-gate.py --self-test` exercises the source
  wiring inventory.

## Open Questions

None.

## Status History

| Date | Status | Note |
|---|---|---|
| 2026-09-18 | DRAFT | Opened LIR verification design. |
| 2026-12-05 | DRAFT | Specified structural verification and native behavioral evidence at the emission boundary. |
| 2026-12-26 | DRAFT | Cross-referenced RFC 0071 for translation validation and the operational MIR reference interpreter; structural scope unchanged. |
