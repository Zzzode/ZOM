# ZOM Remaining Work Task List

Updated: 2026-12-26. The backend emits ELF and Mach-O objects for x86-64
and AArch64 and links hosted executables against the system C runtime and
libc on compatible Linux and macOS hosts. Recursive middle-end lowering,
general-CFG ownership analysis, error-union lowering, scalar generic
monomorphization, and the F1-F4 backend slices have landed. General
legalization, full C ABI coverage, and cross-module generic and
dynamic-interface linking remain open. RFC 0071 defines the staged Track A
formal verification program for the runtime, concurrency primitives,
lowering, protocols, and Core Calculus; its staged paths
(`tests/formal/**`, `docs/formal/**`, `formal/lean/**`) do not exist until
their stage lands.

Tasks are ordered by dependency. Each line names the work, the owning RFC (if
any), and the rough layer. "ICE" entries are compiler crashes observed on
in-repo corpus that must become source diagnostics.

## Resolved

- 2026-09-22. Parser/spec alignment for binding and associated-type member
  forms. The hand-written parser accepted two forms the grammar reference,
  `ZomParser.g4`, and the semantic chapters reject, and the mismatch only
  surfaced as downstream checker invariants:
  - `const` without an initializer was accepted at module/block scope and as a
    class/impl member, then rejected by the checker. The parser now enforces the
    `constDeclarationList` rule (Ch.06, Ch.17) with ZOM2106
    `ConstInitializerRequired`. The checker's ZOM4086 of the same name became
    unreachable and was removed; the failure moved from the checker to the
    parser.
  - An associated type member (`type Item;`) was accepted inside a class,
    struct, or error body even though `classMember`/`structMember` define no
    such element; it is now a parser error ZOM2107
    `AssociatedTypeMemberNotAllowed`. An impl block accepts only the assignment
    form (`type Item = T;`, mandatory `=`, no bound clause), matching
    `implMember`. Impl assignment is now fully implemented (see A7e).
  - A module-scope `let`/`mut` without an initializer is now refused honestly on
    the signature rail with ZOM4087 `ModuleBindingInitializerRequired` after the
    annotation is analyzed (so an ill-formed annotation still reports its own
    diagnostic), replacing an HIR-stage internal compiler error. Definite
    assignment remains specified but unimplemented.
  Also fixed a pre-existing architecture-gate failure by including the canonical
  `checker/body/marker-proof.h` from `mir/build/mir-builder.h` instead of a
  duplicate `MarkerProofEngine` forward declaration. Full serial sanitizer
  suite (335/335) and every architecture/coverage gate pass.

## Phase A -- Close the checker representability cracks (unblocks the middle end)

- [x] A1. AST node/token id space: AttributeList id 0x000 collides with
  SyntaxKind::Unknown; any attributed parameter is seen as Unknown and ICEs
  in the body checker. DONE 2026-09-21 (commit on feat/remaining-work):
  gen-ast.py kNodeKindBase 0x200 offsets emitted node values + category ranges;
  schema fingerprint and name-keyed node-schema lookup unchanged; attributed
  `#[zom::param::move] x: i32` now compiles. Also fixed the interface-body
  bracket heuristic in pattern-parser that misfired ZOM2077 on an attributed
  parameter (outer `#[...]` brackets are not array types).
- [x] A2. Move-self receiver (RFC 0005 OS-3, ZOM4003). DONE 2026-09-22: the OS-3
  detector was dead because `isReceiverName` read the parameter name word as an
  ast::NodeId and compared the node kind to the ThisKeyword *token* kind, while
  that word stores an ast::IdentId; it returned false for every receiver, so
  MovesSelfCause never fired. Rewrote it to compare the interned identifier
  text against `this`, matching the canonical header reader. dyn_move_self_neg_01
  now emits ZOM4003 at the type-formation site; ordinary move parameters are
  unaffected and the other object-safety diagnostics (ZOM4001/4002/4005/4007)
  are unchanged. The positive object-safe dyn *value* path remains the A8 slice;
  the earlier "buildCallableParameters fails / MissingRequiredFact" diagnosis was
  stale -- buildDyn/internExistential already succeed (a mismatched initializer
  reports ZOM4009 with the existential printed).
- [x] A3. Interface inheritance signature publication (RFC 0005 OS-0, ZOM4008).
  PARTIAL 2026-09-22: the binder only resolves names inside detached declaration
  and member bodies, so an interface heritage header never got a node binding
  for its parent path and MarkerShapeInventoryBuilder failed closed with a
  MissingRequiredFact invariant -- a safe locally-defined `interface Child : Base`
  ICEd even without dyn. Added a checker fallback that resolves a relative
  single-segment heritage path to a unique locally-defined named type, preferring
  the binder binding when present. Safe local single/multiple inheritance now
  publishes (signature-facts ztest) and dyn over a child of an object-unsafe
  super emits ZOM4008 (lit). An explicit parent-graph back-edge check now
  rejects self inheritance and behavior-bearing inheritance cycles, which the
  readiness fixpoint alone let through because member-bearing interfaces are
  pre-classified (ztest). Still fail-closed invariants, deferred to A3b:
  undefined/imported parent, a non-interface parent, and duplicate parents
  (these need the structural marker-shape inventory to carry source failures
  instead of a bare reject; cycles also deserve a user diagnostic); inherited
  members/associated types are still reference-only, not added to the child
  inventory (A10/A11/A12).
- [x] A4. DONE. Borrow interface regression tests verify that `fn f<T>() -> T`
  and `fn id<T>(x: T) -> T` publish no return region relation. Slice parameters
  `[T]` and `[i32]` publish valid borrow summaries.
- [x] A5. DONE. Existential marker bounds resolve through local definitions and
  authorized imports in signatures and body annotations. The checker requires
  closed marker interfaces, reports invalid and duplicate bounds at their source
  paths, and interns markers in canonical definition-key order.
- A6. DONE: dyn principals normalize interface aliases, including authorized
  imports and generic defaults. A non-interface definition or alias target
  emits ZOM4110 DynPrincipalNotInterface at the principal and identifies the
  written definition. Unresolvable principals emit ZOM4120.
- A7. DONE 2026-09-22: unknown dyn head binding emits ZOM4108
  DynUnknownAssociatedTypeBinding at the binding node, carrying the written
  name (new SignatureIdentifierDisplayArg) and the principal interface. A name
  inherited from a super-interface emits ZOM4109
  DynInheritedAssociatedTypeBindingUnsupported until inherited head bindings
  are actually built. ZOM4055 duplicate bindings now anchor at the binding and
  pass the principal as its second argument. The SourceTypeBuilder sink reaches
  every signature type-build position (parameters, returns, fields, variants,
  generics, impls, marker impls).
- A7b. DONE: Interface heritage resolves local and authorized imported parents
  through selected imports, module aliases, qualified paths, and type aliases.
  The validator and marker classifier use sorted local type-name indexes for
  O(N log D) lookup across N parents and D local type definitions. Inherited
  marker shape propagates across modules. Parent arity accounts for generic
  defaults, and the signature builder validates the supplied argument types.
  Malformed interface heritage clauses emit
  ZOM4111 HeritageParentNotFound, ZOM4112 HeritageParentNotInterface, ZOM4113
  HeritageDuplicateParent, ZOM4114 HeritageParentIsTypeParameter, and ZOM4115
  HeritageCycle, through InterfaceHeritageValidator as a per-user-module
  pre-gate and a per-module SignatureFactsBuilder check. Alias cycles emit
  ZOM4052, argument count mismatches emit ZOM4016, and unresolved argument types
  emit ZOM4120.
- A7c. DONE 2026-09-23: `dyn I` in an interface-bound position is a closed
  source error everywhere the bound rail runs -- generic parameter bounds
  (`fn f<T: dyn I>()`), associated type bounds (`type X : dyn I;`), and impl
  and generic declaration `where` predicates -- via
  ZOM4121 DynTypeNotAllowedAsBound emitted by SourceTypeBuilder.
- A7d. DONE 2026-09-23: the shared SourceTypeBuilder name-resolution funnel
  now closes an unresolvable named type at every signature position
  (parameters, returns, fields, variants, impl self/interface/targets,
  associated type defaults, type arguments, and the dyn principal) with
  ZOM4120 TypeNameUnresolved, replacing the long-standing dd0442 invariant for
  unresolved type-position names (binder covers let annotations as ZOM3001).
  Associated type bounds additionally classify an unresolved bound as
  ZOM4118 AssociatedTypeBoundNotFound and a non-interface bound as ZOM4119
  AssociatedTypeBoundNotInterface. A repeated bound (`I + I`) on either a
  generic parameter or an associated type is ZOM4122 DuplicateInterfaceBound;
  the associated-type and generic-parameter signature encoders now canonicalize
  their bound order, which also fixed a pre-existing ICE on any legal
  multi-bound parameter (`fn f<T: A + B>()`).
- A7e. DONE 2026-09-23: impl associated type assignment is implemented end to
  end. An interface-declared associated type now publishes a real
  AssociatedTypeSignature (generic parameters, ordered bounds, marker bounds,
  optional default) instead of being skipped, which closes the downstream
  driver MissingProjection module-interface incident. The impl head consumes
  each `type Name = T;` assignment: a name not declared by the interface is
  ZOM4116 ImplAssociatedTypeNotMember, an impl that omits a required
  non-generic associated type is ZOM4117 ImplMissingAssociatedType, and a GAT
  assignment (`type Iter<T> = U;`) is ZOM4123
  ImplGenericAssociatedTypeUnsupported until GAT substitution lands. The
  now-unreachable ZOM4107 was removed.
- A8. PARTIAL 2026-12-09 (native local erasure and reassignment). Annotated
  initializers, returns, and mutable-local reassignment record a verified
  RFC 0005 `DynErase` adjustment. The checker matches a closed, non-generic concrete
  type to a non-generic impl using the principal, its type arguments, and its
  associated bindings. It can select authorized imported interfaces and
  impls. The adjustment names the instantiated principal and the stored
  witness. The checker proves each explicit or principal-inherited marker for
  the concrete type. A missing impl or a missing or explicitly negative marker
  proof reports ZOM4018 at the failed obligation. Native lowering supports
  local initialization and mutable-local reassignment, including writes in
  `if` and `if/else` branches, for closed principals with markers, associated
  type bindings, and type arguments. Markers and bindings are checked
  constraints and carry no runtime data. Returning an existential parameter
  or its local alias preserves the incoming data and vtable pointers through
  LLVM. Concrete parameter and local return erasure reaches ownership-checked
  MIR. Native return erasure requires module-owned constant data and shared
  methods.
- A8b. PARTIAL 2026-12-09 (native local extended argument and field erasure).
  Call arguments and aggregate fields carry the same verified single-step
  adjustment in their enclosing facts. The native expression shapes use a
  fat pointer and a vtable for the closed principal instantiation. The
  principal, its super-interfaces, and the required concrete impls belong to
  the current module. Open work for A8 and A8b includes cross-module vtable
  linking, coercion in conditional value expressions, multiple non-marker
  interfaces in `dyn A + B`, and heap-backed storage for escaping
  non-constant erasure. Generic concrete types or generic impls in the erasure
  path report ZOM4124.
- A9. PARTIAL 2026-12-09 (native local explicit upcasting).
  `value as dyn Target` checks the unique principal inheritance path, exact
  substituted arguments, associated bindings, and marker implication. Invalid
  upcasts report ZOM4044. Native lowering supports closed local hierarchies
  in returns, local initializers, call arguments, and shared dispatch receivers.
  Same-principal casts reuse the vtable pointer. A cast to a super-interface
  keeps the data pointer and loads the target vtable from the source table.
  Imported or open principals and unsupported shapes report ZOM4099 when the
  checker accepts the cast. Cross-module vtable linking and multiple behavior
  interfaces in `dyn A + B` remain open.
- A10. PARTIAL 2026-12-09 (native local extended dispatch).
  Receivers with markers, associated type bindings, or closed principal
  arguments dispatch through the instantiated principal's vtable. Calls can
  select methods on the principal or unambiguous methods on a local
  super-interface. Vtable construction substitutes arguments along transitive
  inheritance edges, deduplicates identical super-interface instantiations,
  and resolves method bodies from each exact local impl. Imported interface
  methods and calls with open principal arguments remain outside native
  dispatch and report ZOM4099. Cross-module vtable linking and multiple
  behavior interfaces remain open.
- A11. Type aliases expand transparently in signatures, implementation
  patterns, and body type annotations. This covers local and authorized imported
  aliases, generic arguments, and defaults that refer to earlier parameters.
  Interface bounds, existential principals and markers, implementation heads,
  and interface heritage use the normalized interface identity.
  Concrete qualified and unqualified associated-type projections normalize to
  their semantic types in signatures and body annotations. Resolution uses
  local and authorized imported impls, concrete generic substitutions, and
  interface defaults, including defaults that reference `Self`. Missing and
  ambiguous projections report RFC 0005 diagnostics ZOM4020 and ZOM4021.
  Open projections such as `<T as I>::Item` and `T::Item` report ZOM4136 while
  their type arguments remain uninstantiated. Candidates that require proof of
  impl constraints also fail closed. A dependent projection TypeDataTag and
  its constraint solving remain open.
- A12. GATs with bounds and default associated types at value/body level.

## Phase B -- Finish the middle end (RFC 0048 recursive builder)

- [x] B1. Migrate remaining statement families off the legacy shape rail:
  full if/else (not only 4-block diamonds), arbitrary while/loop nesting,
  for/iteration, match/SwitchValue, unreachable/break/continue,
  expression statements. DONE 2026-12-10 (PR #70, PR #73, PR #75): general
  statement-level control flow and composed expressions lower through the
  recursive HIR builder and reachable Built MIR CFG with lexical cleanup.
  Full if/else, nested while/do-while/for/for-in loops, match/SwitchValue,
  break/continue/return, expression statements, and unreachable paths are
  covered.
- [x] B2. Unsafe blocks and unsafe expressions (RFC 0007). DONE 2026-12-11
  (PR #71): recursive unsafe blocks and unsafe expressions are admitted.
  Unsafe acknowledgements are verified across Built MIR control-flow edges,
  and raw-pointer acknowledgements report at the dereference.
- [x] B3. Borrow expressions: references (`&T`/`&mut T`), reborrows, deref;
  function arguments that are references. DONE 2026-12-11 (PR #71):
  reference borrows and reborrows, checked dereference loads and writes, and
  reference arguments and returns lower recursively. Borrow origins survive
  call results and branches; expired, moved, or conflicting reference use is
  rejected.
- [x] B4. Composite rvalues: tuples, tuple structs, full enums (not just field
  folds), closures/lambdas, fn pointers. DONE 2026-12-11 (PR #72, PR #73,
  PR #74): structural tuples and positional projections, runtime enum
  construction, fixed-size arrays, closures/lambdas, and function addresses
  with typed indirect calls lower through the native pipeline.
- [x] B5. Enum construction and pattern matching lowering (scrutinee + arms);
  bind/move/copy arm semantics. DONE 2026-12-11 (PR #73): recursive enum,
  tuple, struct, literal, wildcard, and binding patterns lower in match
  statements and expressions; guards evaluate in the arm scope and matched
  values use scoped Copy or Move operations.
- [x] B6. Empty-family and module-statement bodies (ZOM4095 body stage; the
  BodyFactRequirementInventory 3rd OneOf alternative + 2 session call sites).
  DONE 2026-12-12 (PR #75): empty blocks, implicit Unit completion, statement
  sequences, discarded values, and statement-temporary cleanup lower
  recursively. The whole-function shape collector and its materializers are
  retired.
- [x] B7. Closures: capture analysis, closure environment lowering. DONE
  2026-12-11 (PR #74): annotated block and expression closures are enabled by
  default; non-capturing closures carry as typed function values. Non-escaping
  Copy, shared-borrow, mutable-borrow, and Move captures lower to stack tuples
  with a leading environment pointer and per-field cleanup. Closure escape and
  invalid capture or call operations are rejected at their source.
- [x] B8. Phase 3-5 of RFC 0048: generalize structural lowering for control,
  unsafe, borrow, and composite constructs. DONE 2026-12-12 (PR #75):
  ordinary and generic callables route through one recursive builder; task
  operations, dynamic interface operations, and error returns use dedicated
  checked facts and the same Built MIR pipeline. Both expired large-source
  exemptions are removed.

## Phase C -- Ownership / borrow / lifetime (RFC 0007, the big one)

- [x] C1. General region liveness beyond the 4-block/5-block fixed shapes
  (already partial: move-source facts, reducible while). DONE 2026-12-12
  (PR #78): region liveness runs over verified MIR event points, follows
  transitive reference carriers, joins per carrier, and propagates use demand
  only along paths the carrier can traverse. Closed reachable CFGs with
  supported terminators, including irreducible cycles, are admitted, and
  initialization joins apply to back edges returning to the entry block.
- [x] C2. Move-out / move-in / return-of-loan enforcement end to end. DONE
  2026-12-12 (PR #79): reads, writes, borrows, and moves are checked at live
  loan events in all analyzed bodies. References are traced through
  aggregates, copies, overwrite paths, and calls; local loans returned,
  stored into caller-owned slots, or used after storage ends are rejected.
- [x] C3. Loan conflicts (shared vs mutable) wired to ZOM4056-4062 in
  production. DONE 2026-12-12 (PR #79): shared and mutable loan conflicts are
  enforced at live events and projected with their source witnesses,
  preserving independent causes and removing cascades from blocked moves and
  failed borrows.
- [x] C4. Linear resource consumption and the Linear marker boundary;
  ZOM4063 on unconsumed Linear values. DONE 2026-12-13 (PR #80): owned
  linear resources are checked on every normal path before ownership facts
  are published. Entry plans cover owned parameters and nested linear
  components; ZOM4063-ZOM4066 report unconsumed, repeated, and first-consumed
  obligations with source witnesses.
- [x] C5. DONE 2026-12-08. Marker proofs for existentials use explicit marker
  bounds and transitive parents of the principal, markers, and additional
  interfaces through authorized signature lookup. Explicit marker impls keep
  precedence. Reference, tuple, array, and nominal-field proofs recurse into
  existential components and fail when a required marker is absent.
  Built MIR transfers an owned existential carrier by move. Copy lowering
  for that carrier remains open.
- [x] C6. Destructor/drop elaboration for arbitrary types (initial consumer
  was fixed-shape); integrate with general CFG. DONE
  2026-12-13 (PR #81): drop elaboration projects owned parameters, locals,
  and aggregate components across the CFG and selects unconditional cleanup,
  conditional cleanup, or no action from initialization facts at scope
  boundaries, returns, and replacements. Native lowering stages the RHS
  before cleanup, tracks component moves and writes, and guards payload
  access with the active enum tag. A dynamic index that could alias a moved
  non-Copy element is rejected. The dead runtime drop stub was removed by the
  RFC 0069 G4.3 closure; normal-path cleanup uses compiler-side glue and
  vtable drop thunks.
- [x] C7. Unsafe marker/safety boundary (ZOM4091/4092) and extern raw pointer
  boundary. DONE 2026-12-13 (PR #82): unsafe marker overrides are checked
  against the selected policy and canonical Copy identity, unsafe negative
  implementations report ZOM2103, and pointer casts are classified with
  ZOM4013 plus reinterpretation acknowledgement. Direct C and Cdecl calls
  with scalar and pointer carriers lower as ExternCall; references remain
  behind ZOM4084 and unsupported foreign declarations or exported extern
  blocks report ZOM4127.
- [x] C8. NLL-style region inference at general CFG (not just reducible
  shapes). DONE 2026-12-12 (PR #78): loan liveness runs over general verified
  MIR control flow, including irreducible cycles, and feeds region
  membership, borrow conflicts, and move conflicts.

## Phase D -- Error handling ABI (RFC 0006 + RFC 0046)

- [x] D1. Error union semantic type (`error` / `T!`) and raises-carrying
  function signatures. DONE 2026-12-15 (PR #92; canonical error-union value
  type in PR #93): Chapter 11.2 error-union role flow covers BindingFlow,
  ControlFlowJoin, and Coercion origins with control-flow-sound joins and
  loop clearing. Returns in raises callables accept success values, residual
  error values or one residual-union branch, and matching role-bearing error
  unions. Raising concrete inherent methods and raising function-value calls
  publish RaisingCall shape facts.
- [x] D2. `?` propagation, `!` unwrap, forced error operators with real facts
  (not capability stubs). DONE 2026-12-15 (PR #93; raising function pointers
  in PR #94): general recursive HIR/MIR lowering replaces the single-statement
  error-return stub. Raising callables carry the canonical success | raises
  error-union value type with flattened, deduplicated residuals tagged in
  canonical key order. `?!` lowers to discriminant checks with early-return
  cleanup and residual re-tagging; `!!` lowers to the forced-unwrap panic
  edge. Raising destructors, closures, dyn dispatch, and C ABI calls remain
  fail-closed.
- D3. try/catch surface and panic boundaries. PARTIAL 2026-12-15 (PR #94),
  updated for RFC 0046 G3.1: the abort-only panic boundary is implemented.
  Forced unwraps call `__zom_panic` with the verified logical filename, line,
  column, and byte range; the abort renderer writes one bounded canonical
  single-line record to stderr under a process-wide spin lock and terminates
  with exit code 101 without unwinding or running user cleanup. On Linux the
  stderr write and termination use raw `write(2)` and `zomExitGroup(101)` for
  the main thread and raw-clone tasks. The surviving runtime import is checked
  in the native inspection profile. Unwinding is rejected and no try/catch
  surface exists yet.
- D4. Error lowering: landing pads / return-code ABI choice across MIR/LIR;
  forced-error panic/abort ABI (RFC 0046, ACCEPTED). PARTIAL 2026-12-15
  (PR #93, PR #94, PR #95), updated for RFC 0046 G3.1: the error-union
  return-code carrier is implemented across MIR, LIR, and LLVM for single- and
  multi-residual unions with canonical tag order, physical payload field
  mapping, and alias-safe construction. Forced-unwrap panics use the abort-only
  `__zom_panic` path with the fixed single-line record, exit code 101, and no
  G4 cleanup on the abort edge. Forced-cast panic parity (`as!` lowering) is
  G3.2 and remains gated on RFC 0005 `CastMode::ForcedChecked` production and
  validator admission; unwinding, landing pads, and try/catch remain open. Any
  unwind strategy must reuse RFC 0069 G4 normal-path drop actions rather than
  defining a second cleanup semantics.
- D5. Error-region output relationships in borrow.

## Phase E -- Generics / monomorphization (gate to general codegen)

- E1. Generic function and generic type instantiation pipeline
  (substitution + witness args -> InstanceId). PARTIAL 2026-12-14 (PR #86,
  PR #88, PR #89): the scalar free-function slice of RFC 0056 lands. Call
  sites keep ordered parameter keys and resolved types, freeze canonical
  substitutions and witness arguments, and publish per-instance InstanceId
  identities through the monomorphization fixpoint. Generic type
  instantiation and non-scalar carriers remain open.
- E2. Trait bound solving / coherence checks in the body (beyond signature
  admission): positive + negative coherence, orphan rule at impl bodies.
  PARTIAL 2026-12-14 (PR #88): duplicate ordinary and marker impl heads are
  rejected on the later source declaration with ZOM4017 and a ZOM4071
  PreviousImplHere note; the Chapter 22 marker locality orphan rule runs in
  both the signature rail and global coherence. Bounded free generic calls
  solve interface and marker bounds against the frozen coherence view and
  publish ordered witness rows verified by MonoInstanceSetVerifier. Generic
  or conditional impls, cross-module impls, unresolved bound arguments,
  non-scalar carriers, and builtin or structural marker proofs still drain
  to ZOM4099. Cross-module and cross-package coherence remains proposal-only
  under RFC 0008 and RFC 0012.
- [x] E3. Monomorphization pass producing per-instance LIR; makes InstanceId
  exist so per-instance LIR verification faults become representable. DONE
  2026-12-14 (PR #89): monomorphized instances carry their InstanceId and
  canonical identity frame into `lir::Function`. The LIR verifier rejects
  invalid or duplicate identities and `zom.mono.` symbol or owner
  disagreement, and instance-owned LirVerification findings project through
  the Lir producer.
- E4. Generic trait methods / associated types in codegen. PARTIAL
  2026-12-15 (PR #91): generic trait and impl methods on closed concrete
  nominal receivers (`&S` and `&mut S`) resolve with implicit or explicit
  type arguments, solve bounds with selected-impl associated bindings, and
  flow through monomorphization to native code. Inherent methods take
  precedence over same-named trait-impl methods. Abstract and parameterized
  associated-type projections (`Self::Assoc` and `<T as Trait>::Assoc`)
  remain fail-closed with ZOM4136 and are deferred to E4b.

## Phase F -- Backend generalization (RFC 0010/0021)

- F1. General MIR-to-LIR legalization beyond admitted constructs. PARTIAL
  2026-12-16 (PR #95): constant non-negative integer powers lower across
  every integer width, zero-sized aggregate and error-union layouts compact,
  error-union role carriers map physical payload fields and stage
  construction in a temporary slot, tagged enum downcast payload offsets
  resolve, and process-entry wrappers cover unit and raising entries.
  Dynamic exponents, block-parameter SSA, and other operation legalization
  remain open and fail closed.
- F2. Complete the target C ABI, including floating-point aggregates,
  signed narrow integer contracts, and variadic calls. PARTIAL 2026-12-16
  (PR #96): SysV AMD64 and AAPCS64 support covers recursive eightbyte
  classification, register budgets and byval/sret fallback, homogeneous
  floating-point aggregates, narrow-integer signext/zeroext contracts, and
  variadic calls with ISO C promotions. Full platform ABI coverage beyond
  the admitted subset, runtime variadic declarations, and unwinding remain
  fail-closed.
- [x] F3. General aggregate codegen: full structs/enums by value, fat pointers
  for slices/trait objects. DONE 2026-12-17 (PR #97): full nominal struct
  and multi-variant enum by-value lowering, alias-safe aggregate
  construction, nominal constant folding, nested aggregate and enum flows,
  slice fat-pointer carriers with bounds checks and subslices, and
  trait-object fat-pointer codegen for zero-sized and aggregate erasure with
  dynamic-dispatch argument erasure land. Dynamic arrays, multi-behavior
  dyn upcasts, open generic dyn types, and extern "C" fat pointers remain
  fail-closed.
- [x] F4. Real reference/raw-pointer lowering. DONE 2026-12-18 (PR #98):
  safe references and raw pointers have distinct verified LIR and LLVM
  contracts over the shared ptr(0) carrier. Safe references carry nonnull,
  alignment, and dereferenceable attributes on parameters and returns;
  pointer ordering uses unsigned predicates; null-pointer constants
  materialize safely; dereference and pointer-cast endpoints are strictly
  validated; nested reference chains unwrap; overwrite drops through `&mut`
  chains lower; and extern "C" rejects safe references while admitting
  raw-pointer chains. Frontend pointer ordering (ZOM4029) and direct
  null-to-raw coercion (ZOM4009) remain rejected at source.
- [x] F7. Full linked executable beyond the bundled start entry: libc interop,
  real `main`, args/env. DONE 2026-12-19 (commit 48d25d5b): hosted executable
  linking replaces the freestanding Linux entry with a C
  `main(argc, argv, envp)` runtime entry that forwards to `zom.module_init`
  and exits through libc. Linux links the verified CRT objects, `libc.so.6`,
  and an explicit `PT_INTERP` with `-pie`; macOS stages Apple linker support
  dylibs inside the transaction tree. LIR and LLVM select hosted `main`
  signatures and wrap zero-argument or unit/string/raising entries; `zomc
  run` forwards program arguments after `--`, inherits the environment,
  streams stdout and stderr directly, and returns the program exit status.
  Unrestricted source FFI, dynamic arrays, and non-hosted parameterized
  entries remain fail-closed or object-only.

## Phase G -- Runtime

- G1. Managed allocator runtime ABI delivered: `runtime/alloc.{h,c}` exports
  the hosted C11 `__zom_heap_alloc`, `__zom_heap_alloc_zeroed`,
  `__zom_heap_realloc`, and `__zom_heap_dealloc` family (distinct from the
  RFC 0063/0064 freestanding `__zom_alloc`/`__zom_free` entries) with edge
  handling, raw-task thread rejection, LIR authentication, LLVM
  required-symbol propagation, code-section executable inspection, and
  O0/O2 production hosted link/publication tests. Source-level `new`/`delete`
  lowering remains fail-closed pending an RFC 0052 contract for syntax,
  ownership, deterministic cleanup, and any closed-enum extensions.
- G2. GC or ownership runtime hooks for the Copy/Linear model.
- G3. Panic/unwind runtime ABI. RFC 0046 is accepted; G3.1 delivers the
  abort-mode panic renderer with the canonical single-line stderr record, fixed
  8,192-byte stack buffer, process-wide atomic spin lock, raw Linux `write(2)`
  plus `exit_group(101)` path for main and raw-clone tasks, and exit code 101
  without unwinding or cleanup. Forced-cast (`as!`) panic lowering is G3.2,
  gated on RFC 0005 `ForcedChecked`; unwind remains open and must reuse the
  RFC 0069 G4 normal-path drop actions.
- [x] G4. Normal-path drop glue for all representable admitted shapes and
  runtime __zom_* ABI completion (with deferred shapes). DONE 2026-12-24:
  G4.1 covers object and tagged union/error-union cleanup in reverse canonical
  order, G4.2 covers owned `dyn` vtable drop glue, dynamic drop actions,
  vtable drop slots, thunks, and owned-erasure storage rules, and G4.3
  removes the dead runtime drop stub from the runtime archive, the closed
  nine-symbol LIR runtime domain, RFC 0068, tests, coverage requirements, and
  docs. Structured glue and vtable thunks are the sole normal-path drop
  mechanism. `DynamicArray` and generic or open generic `dyn` drop glue remain
  fail-closed per RFC 0069 and are deferred to F3 and E1 respectively.
- G5. Static initializers / module init execution semantics. RFC 0070
  Milestone 2b implements the read-only slice: module-scope `const` bindings
  value-substitute in HIR without storage, immutable `let` bindings lower to
  deterministic read-only constant globals with natural layout, on-demand
  zero-sized sentinels, `GlobalLoad`/`GlobalAddr` lowering, source-ordinal
  fallback entry synthesis, and fail-closed structural/LLVM guards against
  initializers and writable or cross-module storage. Dynamic module
  initialization, mutable globals, and cross-module immutable storage remain
  open for Milestone 3.
- Exit criteria (RFC 0071): G1-G4 runtime units have Layer 1 CBMC harnesses
  with `--unwinding-assertions`, `__CPROVER_cover` reachability, and seeded
  mutation passing; `runtime/freestanding-alloc.c`, `runtime/refcount.h`,
  `runtime/panic.c`, and `runtime/task/*` have Layer 2 GenMC RC11 and IMM
  harnesses passing; panic-101 transitions are covered by the Layer 4
  protocol model; the unversioned assurance manifest records bounds, tool
  identity digests, and TCB entries discharged.

## Phase H -- Concurrency (chapter 15, design only today)

- H1. async/await and Future state machine lowering (coroutine elaboration
  RFC 0007).
- H2. Task / nursery scheduling runtime.
- H3. Channel primitives and Sendable/Sync marker enforcement across capture.
- H4. Mutex/Shared primitives and their thread-safety proofs.
- H5. Cancel primitives.
- Exit criteria (RFC 0071): before RFC 0063 or RFC 0064 primitives change
  protocol state transitions, Layer 4 TLA+/Apalache or Quint specifications
  for channels, `select`, futexes, work-stealing, and cancellation pass and
  runtime trace validation is active; the corresponding Layer 2 GenMC RC11
  and IMM harnesses pass with sound spin-loop bounds; and module
  initialization plus panic-101 transitions for pending RFC 0070 are modeled
  once that draft is accepted.

## Phase I -- FFI / interop (chapter 18)

- I1. extern fn declarations with real ABI (binder accepts shape today).
- I2. C type interop (C strings, raw pointers, struct layout).
- I3. `#[zom::ffi]` / `@foreign` blocks and safe wrappers.
- I4. Linker invocation for external libraries beyond the bundled runtime.

## Phase J -- Standard / core library

- J1. Source-backed core library (RFC 0025): done. The core library ships
  as a standard ZOM package with a `Zom.toml` manifest and self-hosted
  `.zom` sources under `core/src/` (`core`, `core::marker`, `core::prelude`).
  The CLI reads the manifest to discover the source root and compiles core
  through the same pipeline as user code.
- J2. Primitive methods (int arithmetic full set, string, array, slice,
  option/result combinators).
- J3. Collections: Vector, String, HashMap implemented in ZOM.
- J4. Core distribution packaging/install and std stability ladder.
- Exit criteria (RFC 0071): J1-J4 core library and base containers carry
  RFC 0067 native contracts at Level 1 and Level 2 plus the contract lock;
  core ownership, borrowing, linear consumption, or drop semantic changes
  update the Layer 5 Lean 4 Core Calculus and its obligation bridge; and
  Track A harnesses verify the runtime and lowering mechanisms these
  containers rely on without substituting ordinary unit tests for formal
  evidence.

## Phase K -- IDE / tooling (RFC 0023)

- K1. Finish CST->AST replacement (RFC 0023 D1-D5); text-sync atomically
  coupled to crate resolution.
- K2. LSP server `zomc lsp`: T1 transport landed; T2 text sync, T3
  lifecycle + crate resolution needed.
- K3. Semantic tokens, hover, completion, go-to-def, diagnostics over
  snapshots.
- K4. IDE service 3b: crate resolution in the single-file/IDE path.

## Phase L -- Process / governance / verification

- L1. Review the structural verification contract and native behavior tests
  under RFC 0053 before moving the RFC from DRAFT to REVIEW.
- L2. Incremental query closure (RFC 0017/0018/0019/0020/0027/0028): the
  IDE and batch paths share revisioned snapshots. Extend tracked dependencies
  through Checker and IR to increase the scope of incremental reuse.
- L3. Re-record the IR/process parity baseline once remaining checker ICEs
  reach zero (currently 9/61 sample ICE).
- L4. Coverage CI lane with backend-enabled instrumented build.
- Exit criteria (RFC 0071): Stage 0 through Stage 5 gates are recorded with
  ROI and stop-loss decisions; the Stage 0 implementation follow-up commit
  (cf3778d8) owned by `verification` has set top-level
  `codecov.notify.after_n_builds: 3` in `codecov.yml` for `linux-sandbox`,
  `unittests`, and `backend-llvm` and has registered the formal-verification
  ownership globs in `.codex/subagents/manifest.yaml`; CI Tier 0 stays within
  5-10 minutes for triggered layers and Tier 1 runs post-merge or nightly;
  every harness has cover or reachability evidence and seeded mutation; and
  the unversioned assurance manifest and TCB ledger are deterministic and
  fail closed on missing or mismatched tools.

## Formal Verification Track (RFC 0071)

Track A (RFC 0071) is staged behind ROI and stop-loss gates. Each stage lands
its harnesses, cover and mutation evidence, tool identity pinning, assurance
manifest entries, and CI wiring together. Track B (RFC 0067) owns user-program
contracts and the Level 0 through Level 4 ladder; RFC 0053 remains structural
LIR verification only.

- Stage 0 (guidance, contracts, and coverage flags): delivered in two separate
  commits. The Stage 0 documentation and contract landing lands RFC 0071 in
  `DRAFT` status, updates `AGENTS.md`, `.codex/rules/testing.md`, subagent
  guidance, `tests/README.md`, RFC 0067 and RFC 0053 cross-references, and this
  task list, and defines the unversioned assurance manifest and TCB ledger
  contract. The Stage 0 implementation commit (cf3778d8) owned by `verification`
  sets top-level `codecov.notify.after_n_builds: 3` in `codecov.yml` for the
  three upload flags `linux-sandbox`, `unittests`, and `backend-llvm` so Codecov
  waits for all three expected uploads, and registers the ownership globs
  (`docs/formal/**`, `formal/lean/**`, `codecov.yml` under `verification`;
  `.codex/rules/**` under `task-router`) in `.codex/subagents/manifest.yaml`.
  Those directories, formal harnesses, CMake targets, and CI Tier 0 and Tier 1
  jobs remain staged and uncreated until their owning RFC 0071 stages land. Pin
  tool identity digests. Exit gate: documentation and repository gates pass
  and no unlanded harness, CMake target, or CI job is claimed. Stop-loss: stop
  before any harness path exists.
- Stage 1 (Layer 1, CBMC): add `tests/formal/cbmc/` harnesses for
  `runtime/freestanding-alloc.c`, `runtime/refcount.h`, `runtime/panic.c`,
  `runtime/alloc.c`, `runtime/entry.c`, `runtime/process.c`, and
  `runtime/task/*`; require `--unwinding-assertions`, `__CPROVER_cover`
  anti-vacuity, seeded mutation, and fail-closed missing-tool behavior; wire
  Tier 0 and Tier 1 once harnesses land. Stop-loss: stop after landed
  harnesses and record the rest as explicit TCB entries if maintenance cost
  or modeling gaps exceed budget.
- Stage 2 (Layer 2, GenMC): add `tests/formal/genmc/` harnesses for free-list
  CAS, refcount acquire/release barrier, panic spin lock, RFC 0063 `Atomic*`,
  `MemoryOrdering`, futex, channels, `select`, and RFC 0064 work-stealing and
  cancellation under RC11 and IMM; require ARM64 and RISC-V reorderings, sound
  spin-loop bounding, DRF, ABA and UAF freedom, linearizability, and
  fail-closed bound exhaustion. Stop-loss: keep proven primitives and record
  unexplored ones as unverified TCB entries without loosening bounds silently.
- Stage 3 (Layer 3, translation validation and differential oracle): add
  `tests/formal/alive2/` with Alive2 `-O0` and `-O2` equivalence, zero
  `undef`/`poison`/UB in admitted functions, the fail-closed
  MIR-to-LIR-to-LLVM contract for x86-64 and AArch64, and an independent
  mismatch checker bound to RFC 0067 `ErasedMirRevisionId`, `CoverageDigest`,
  `CanonicalVerificationInput`, `VerificationArtifactBinding`, and
  `verify-manifest.json` identities, satisfying criteria (a) through (d);
  add `tests/formal/differential/` with the operational MIR reference
  interpreter (Tree-Borrows-inspired aliasing, RFC 0069 reverse drop, RFC 0046
  panic-101) and type/ownership-directed differential fuzzing to close RFC
  0053's behavioral gap. Stop-loss: admit only the subset that can be stated
  without major compiler restructuring and report backend equivalence as
  partial.
- Stage 4 (Layer 4, protocol specs and trace validation): add
  `docs/formal/specs/` TLA+/Apalache or Quint specifications for pending RFC
  0070 module initialization DAG and panic-101, RFC 0063, RFC 0064, RFC
  0007/0069 NLL and drop lifecycle, and RFC 0017 QueryDB red-green
  memoization and cancellation; add runtime trace validation; require the
  model check before concurrency, lifecycle, memory-model, or
  module-initialization RFCs move to `ACCEPTED`. Stop-loss: gate active RFCs
  first and mark unmaintained specs as process gaps.
- Stage 5 (Layer 5, Lean 4 Core Calculus and certificates): add
  `formal/lean/` with Copy and Linear ownership, NLL borrowing, reverse drop,
  dual-exit `raises`/panic-101, the RustBelt/Iris soundness obligation bridge
  to Layers 1 and 2, shared pinned Lean 4 kernel and minimal axiom whitelist
  with RFC 0067 Level 4, and Alethe/Carcara checkable SMT certificates.
  Stop-loss: stop after the feasibility spike if the kernel-budget exceeds the
  ROI gate and keep explicit TCB entries.

## Suggested critical path

A1 (id collision) -> A3/A4/A5 (representability) -> B8 (remove shape rails)
-> C1-C8 (ownership) interleaved with E1-E3 (monomorphization) -> F1-F3
(general codegen) -> J1-J2 (core lib) is the route from "runs scalar
programs" to "runs general ZOM programs". D and H can proceed in parallel
once B and C land.
