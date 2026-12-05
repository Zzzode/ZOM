# Lowerable Constructs

Updated: 2026-12-05

## Authority And Status

This implementation guide describes operations emitted by the compiler.
Source semantics come from the language specification. RFC 0048 defines
the recursive construction and verification contracts. Source admission
and target legalization still constrain which programs reach native execution.

## Role In The Pipeline

`HirBuilder` materializes verified checked facts into explicit typed
edges. The independent `HirVerifier` checks the resulting graph.
`BuiltMirBuilder` calls `buildRecursiveFunction` for callable bodies and
publishes a candidate through `BuiltMirVerifier`. The session retains the
verified artifacts for the ownership pipeline. The CLI passes
ownership-checked bodies and concrete instances to
`MirToLirLowering::lowerModule` and runs `LirStructuralVerifier` before
LLVM translation. LLVM checks its own IR before object emission.

## Production Profile

| Source constructs | HIR and Built MIR | Project-native coverage |
|---|---|---|
| Scalar module initialization, literals, and local and parameter reads | Typed literal and place records become constant, copy, or move operands. Module values have a module-initializer result slot. | `hir-module-test`, `built-mir-test`, `installed-consumer` |
| Arithmetic, comparisons, and short-circuit logic | Binary edges are lowered recursively. Arithmetic and comparisons produce typed assignment rvalues. Logical branches evaluate the right-hand expression only on the required edge. | `nested-binary-consumer`, `logical-and-return-consumer`, and `logical-or-return-consumer` |
| Mutable local writes and initializer-less bindings | Local writes retain their initialize or overwrite classification. Ownership checks both assignment operands against the pre-write state. | `ownership-event-overlay-test`, `mut-late-init-consumer`, and the two arithmetic self-read diagnostics fixtures |
| Aggregates, field projections, enum discriminants, and tuple payload extraction | Aggregate and projection records produce typed places and extraction rvalues. Imported enum declarations supply the admitted discriminant and payload layout. | `imported-enum-match-consumer`, `enum-match-tuple-destructure-consumer`, and `enum-match-tuple-destructure-3arm-consumer` |
| Conditionals, while and do-while loops, and nested for loops | The builder emits switches, jumps, and explicit continuation blocks. A for loop's update edge is the continue target. Break reaches the selected loop's exit. | `hir-module-test`, `conditional-consumer`, `labeled-break-consumer`, and `labeled-continue-consumer` |
| Source and instance calls | A call writes its destination on the normal edge. Module lowering indexes source definitions and verified instance identities and resolves each call from its identity. | `generic-identity-consumer`, `generic-multi-instance-consumer`, and `generic-binary-consumer` |
| Callable addresses, receiver adjustment, and receiver dispatch | MIR keeps code pointers, checked borrow and move adjustments, and receiver-activation effects. LIR builds typed direct or indirect calls from those operands. | `ownership-event-overlay-test`, `three-parameter-nested-binary-closure-consumer`, and `dyn-live-erase-consumer` |
| Reborrows, raw pointer reads and writes, and unsafe blocks | Borrow statements retain the source place and mutability. Unsafe regions carry Enter and Exit boundaries around the operation. | `compiler-session-test`, `nested-unsafe-consumer`, and `pointer-assignment-consumer` |
| Lexical scopes and structured task operations | Scope nodes own body edges and value scopes own a result edge. Spawn and join write destinations on their normal edges. LIR carries the runtime symbols and ABI carriers on the external calls. | `hir-module-test`, six scope fixtures on `native-run-cli`, and the `task-spawn-consumer` family |
| Admitted forced unwrap of a raising call | A call continuation extracts and checks the error-union tag, branches to the failure block, and extracts the success payload. | `error-unwrap-consumer` and `error-unwrap-argument-consumer` |

Native object and run tests exercise the lowering and structural boundaries
through the CLI on a matching Linux or macOS host. The named fixtures cover specific source
forms. Typed operations compose within the source and target admission
boundaries.

## Verified Guarantees

HIR validation checks typed graph edges, source spans, and retained semantic
evidence. Built MIR validation checks types, places, block reachability,
terminators, and lineage. Ownership initialization carries facts through
control-flow joins and reports source use before initialization.
LIR validation checks the module's types, layouts, symbols, and successors.
Native execution tests check the effects of admitted programs after LLVM
verification, linking, and publication.

## Known Gaps

- Source admission remains bounded for general control flow, generic
  receiver and capture combinations, task fan-out, and borrowed captures.
- Ownership analysis has open region, capture, typestate, and coroutine work.
- General platform ABI classification, unwinding, and cross-target native
  execution remain open.

See [HIR](hir.md), [Built MIR](built-mir.md), [LIR](lir.md), and
[LLVM Backend And Object Emission](llvm-backend-and-object-emission.md)
for the scope of each stage.
