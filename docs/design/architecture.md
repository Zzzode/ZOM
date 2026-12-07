<!-- @dsCard group="Design Documents" name="ARCHITECTURE" -->
# ZOM Compiler Architecture - Current Implementation

Updated: 2026-12-06

This document describes executable code in the repository. RFC status and
future contracts are tracked under `docs/rfc`; a contract is listed here only
when a production path constructs and verifies it.

## 1. Production Status

The compiler currently provides:

- verified package, target-selection, source-snapshot, crate-graph, and
  build-script-plan admission, plus a session API for build-script execution;
- lazy lexing, direct recursive-descent AST construction, schema verification,
  and retained parser token snapshots, with an explicit entry point for
  byte-covering lexemes, construction events, and recovery records;
- fixed-point structural module discovery;
- one session-owned semantic context, frozen identity registries, and one
  canonical semantic type store;
- one session-owned incremental query database and scheduler with a generated
  descriptor inventory, exact source, package, topology, selected-source,
  definition-authority, and readiness inputs;
- a complete verified module graph before binding starts;
- verified module-body, named-item, and stable owner-body semantic syntax
  separated from revision-local source provenance;
- dependency-ordered module binding with immutable binding metadata and export
  surfaces;
- canonical signature, coherence, module-interface, checked, dispatch, and
  borrow-evidence publication for the supported source subset;
- checked-module assembly, semantic HIR, and evidence-bound Built MIR,
  committed atomically by `CompilerSession`; and
- deterministic canonical diagnostics with terminal and IDE projections.

The production path remains partial in these areas:

- ownership facts, drop/coroutine elaboration, and executable-MIR verification
  exist for admitted shapes, while general region/capture/typestate completion
  remains gated;
- body checking and exhaustiveness cover only the admitted checker inventory;
- native LIR and the C ABI cover the admitted constructs and carrier set.
  General legalization and unrestricted source FFI remain open; and
- the recoverable parser records live MissingToken/MissingSubtree/SkippedTokens
  for explicit consumers. The semantic snapshot facade publishes clean ASTs and
  source diagnostics. Recovery-tree publication through the facade remains open.

`CompilerSession::checkSources()` stages every checker, evidence, CheckedModule,
HIR, Built MIR, ownership overlay and facts, ownership-checked MIR,
and verified executable MIR publication before mutating session state. A
missing required fact or any source, identity, codec, or IR invariant rejects
the entire stage.

## 2. Live Module Inventory

Direct compiler includes follow sixteen layers. A compiler module can include
its own headers and the public headers of explicitly declared lower-layer
modules. `scripts/check-module-layering.py` validates the direct dependency
matrix, detects cyclic components, and checks private headers and namespace
ownership. Compiler module namespaces follow `zomlang::compiler::<module>`.
Forward declarations and template specializations retain the namespace of the
declared symbol or primary template.
Repository lint runs the gate and its mutation tests. CMake independently
enforces acyclic target dependencies with `GLOBAL_DEPENDS_NO_CYCLES`.

| Layer | Compiler modules |
|---|---|
| L00 | `basic`, `syntax` |
| L01 | `identity`, `lsp`, `source`, `trace` |
| L02 | `ast`, `diagnostics`, `target`, `type` |
| L03 | `lexer`, `package`, `query` |
| L04 | `cst` |
| L05 | `format`, `parser` |
| L06 | `binder`, `ide` |
| L07 | `workspace` |
| L08 | `checker` |
| L09 | `ir` |
| L10 | `artifact`, `interface` |
| L11 | `hir` |
| L12 | `mir` |
| L13 | `lir`, `ownership` |
| L14 | `backend`, `mono` |
| L15 | `driver` |

| Path | Responsibility | Published result |
|---|---|---|
| `compiler/basic` | Supply shared compiler utilities, incident primitives, and SHA-256 | thread pools, incident descriptors, and digests |
| `compiler/syntax` | Define shared syntax kinds and lexical utilities | `SyntaxKind`, `syntax/generated/node-kind.inc`, and Unicode identifier classification |
| `compiler/source` | Own source buffers and source locations | `BufferId`, `SourceLoc`, source text views |
| `compiler/target` | Admit canonical compilation targets | `TargetRegistrySnapshot` and `VerifiedTargetSelection` |
| `compiler/lexer` | Produce tokens on demand | parser-consumed tokens |
| `compiler/parser` | Parse a retained source snapshot directly into schema-verified syntax | `ast::Tree`, `ParsedTokenSnapshot`, and opt-in `RecoverableSyntaxTree` |
| `compiler/cst` | Validate the byte-covering lexeme and recovery streams and replay explicit tooling events | `VerifiedLexemeStream`, `RecoverableSyntaxTree`, and `ParseSyntaxVerifier` |
| `compiler/query` | Own tracked inputs, immutable snapshots, dependency validation, red-green memo reuse, revision-local capabilities, complete-context snapshot admission, and deterministic demand telemetry | `QueryDatabase`, `QuerySnapshot`, `QueryCapabilityLease`, dependency groups, and memo metadata; see [Incremental Query Runtime](query-runtime.md) |
| `compiler/ast` | Own immutable schema-backed syntax | `Tree`, `NodeId`, schema verification, deterministic dumps |
| `compiler/identity` | Define and freeze canonical semantic identities | context-branded package, crate, source, module, definition, impl, and type handles |
| `compiler/package` | Resolve packages, construct crate graphs, and admit source snapshots and build scripts | `VerifiedCrateGraph`, verified package inputs, and finalized compilation roots |
| `compiler/workspace` | Discover modules and materialize incremental graph and binding queries | module graph, named-item and owner-body facts, and verified bound modules |
| `compiler/driver` | Own the session and sequence graph, parse, bind, check, evidence, HIR, and MIR boundaries | session diagnostics, evidence repositories, and atomic stage publications |
| `compiler/binder` | Admit parsed modules, derive and resolve canonical dependencies, verify graph and binder input, construct scopes, resolve names, and publish export surfaces | `VerifiedParsedModule`, `VerifiedModuleGraph`, `VerifiedBindingOutput` |
| `compiler/type` | Canonicalize and intern closed semantic type payloads and define core distribution inputs | `SemanticTypeId`, immutable lookup views, and core semantic configuration |
| `compiler/checker` | Admit source surfaces and verify signatures, coherence, inference, body facts, dispatch, and borrow surfaces | revision-bound verified fact families and repository leases |
| `compiler/interface` | Construct module interfaces and project imported signatures, coherence, and borrow evidence | verified interfaces, signature views, and evidence |
| `compiler/hir` | Assemble checked modules and lower admitted source into HIR | `VerifiedCheckedModule`, `VerifiedHirModule` |
| `compiler/mir` | Lower and independently verify evidence-bound Built MIR | `VerifiedBuiltMir` |
| `compiler/ownership` | Derive and structurally verify move/loan/region/init facts and elaborate drops and coroutines | `CheckedMir`, `VerifiedExecutableMir` |
| `compiler/lir` | Lower admitted MIR shapes into the target-aware LIR slice | `lir::Module` checked by `LirStructuralVerifier` before translation |
| `compiler/backend/llvm` | Translate LIR to verified LLVM IR and emit native objects | `LlvmTranslationResult` (verified textual IR and object bytes) |
| `compiler/ir` | Own canonical IR identity, shared layouts and source tables, and the failure algebra | IR identities, layout data, source references, and typed IR failures |
| `compiler/artifact` | Select host toolchains, plan linking, inspect executable images, and publish native artifacts | `VerifiedLinkPlan` and `PublishedExecutableArtifact` |
| `compiler/format` | Format source over the lexeme stream and Doc IR | `zomc fmt` core |
| `compiler/ide` | Project language services onto published semantic snapshots and adapt editor documents | semantic snapshot facade, editor document adapter |
| `compiler/lsp` | Serve the lifecycle-only Language Server Protocol over stdio | `zomc lsp` base-protocol transport |
| `compiler/diagnostics` | Validate the catalog, collect and materialize canonical user diagnostics, apply display policy, render terminal output, and project diagnostics-pipeline incidents | sealed `CompilationDiagnosticFacts`, immutable `ResolvedDiagnosticBatch`, `DiagnosticPolicyResult`, and registered incident descriptors; see [Diagnostics Architecture](diagnostics.md) |
| `tools/zomc` | Admit a workspace and invoke the production session | `compile`, `build`, `run`, `fmt`, and `lsp` subcommands; `run` executes on a compatible Linux or macOS host |
| `libraries/zc` | Own the core ownership, container, string, sum-type, and exception library | `zc::Own`, `zc::Vector`, `zc::String`, `zc::Maybe`, `zc::OneOf` |
| `runtime` | Provide the platform entry and the pure C ABI archive | process exit, panic, trivial drop, and task spawn/join |

Stable Binder query identities are canonical package, crate, source, module,
definition, implementation, and owner keys. Active semantic publications use
context-branded `DefId`, `ImplId`, `ModuleId`, and module-local `ScopeId`;
semantic types enter through `SemanticTypeStore`.

## 3. Session Pipeline

```mermaid
flowchart TD
    W["Workspace and invocation"] --> P["Verified package request"]
    P --> T["Verified host and target selections"]
    P --> R["Resolved package graph and source snapshots"]
    R --> B["Verified build plan and available finalized roots"]
    T --> S["CompilerSession"]
    B --> S
    S --> Q["Session-owned QueryDatabase"]
    Q --> D["ParseSource and fixed-point structural discovery"]
    D --> U["Unbranded parsed modules"]
    U --> SI["Freeze source identities"]
    SI --> PS["VerifiedParsedModule sequence"]
    PS --> MI["Freeze module identities"]
    MI --> F["ContextFingerprint"]
    F --> DI["Freeze definition and impl identities"]
    DI --> G["VerifiedModuleGraph"]
    PS --> G
    G --> TI["Exact topology and selected-source inputs"]
    TI --> MB["ModuleBodySyntax and ModuleBodyProvenance"]
    MB --> AP["Atomic definition authority replacement"]
    AP --> NI["NamedItemSyntax and NamedItemProvenance"]
    NI --> O["Dependency-order binder scheduling"]
    O --> VI["VerifiedBindingInput per module"]
    VI --> VO["VerifiedBindingOutput per module"]
    VO --> VBM["VerifiedBoundModuleInput"]
    VBM --> C["Verified checker fact families"]
    C --> BE["Verified BorrowEvidence"]
    C --> CM["VerifiedCheckedModule"]
    BE --> CM
    CM --> H["Verified semantic HIR"]
    H --> M["Verified Built MIR"]
    T --> TR["TargetRegistrySnapshot"]
    TR --> VT["VerifiedTargetSelection"]
```

### Parse and discovery

`parseSources()` starts from finalized crate roots. It repeatedly stages exact
source snapshots and compilation options, demands `ParseSource` for the
canonically ordered set of unparsed source identities, verifies the query
result against the immutable source snapshot, derives structural module
dependency requests, and admits any newly discovered source. The loop ends
only when no source remains.

The session then freezes source identities, promotes every parser result to a
context-branded `VerifiedParsedModule`, freezes module identities, computes the
semantic context fingerprint, freezes definition and impl identities, verifies
one frozen definition inventory per module, resolves structural module paths,
and publishes the complete `VerifiedModuleGraph`.

`Lexer::lex(Token&)` feeds a Lazy TokenStream on demand. `TokenCursor` provides
bounded lookahead and rewind while retaining parser-visible tokens.
`Parser::parse()` writes typed nodes through `ParserSyntaxFactory` into
`ast::TreeBuilder`. It publishes the tree through `ast::verifySchema` and
returns `zc::none` on an error-level lexical or syntax diagnostic.

`Parser::parseRecoverableSyntax()` uses the same grammar with
`ParserEventBuilder`. It pairs construction events with a verified Token/Trivia
byte partition and a verified recovery sequence to produce a
`RecoverableSyntaxTree`. Explicit consumers can use `ParseSyntaxVerifier` to
validate eligible events and replay them into a schema-verified tree.

### Binding

`bindSources()` selects only modules whose graph dependencies already have a
verified binding publication. For each module it constructs a requester-owned
graph view, imports only verified dependency export surfaces, verifies the
complete `BindingInputCandidate`, and calls `runBinding()`.

Before binding starts, the session stages exact active-crate, active-module,
dependency, selected-source, and source-snapshot inputs and verifies the
query-derived module order against the frozen module graph. It then refreshes
the complete active-definition authority map in one transaction and restores
readiness only with the complete set fingerprint. The session publishes and
admits the captured compilation context on the successful bind path, so
named-item, owner-body, module-graph, and bound-module provenance capabilities
are production Binder roots (see [Incremental Query Runtime](query-runtime.md)).
No query provider may scan session registries or other untracked state.

Successful binding publishes one atomic `VerifiedBindingOutput`:

```mermaid
flowchart LR
    I["VerifiedBindingInput"] --> B["Scope and name binding"]
    B --> M["VerifiedBindingMetadata"]
    B --> E["VerifiedExportSurface"]
    M --> O["VerifiedBindingOutput"]
    E --> O
```

Source rejection publishes canonical diagnostic facts but no semantic output.
An identity or Binder invariant publishes a bounded incident descriptor and no
partial metadata or export surface.

### Checking and emission

`checkSources()` consumes sealed `VerifiedBoundModuleInput` values and stages
canonical signature facts, coherence, module interfaces, checked facts,
dispatch facts, and borrow evidence. It then assembles `VerifiedCheckedModule`,
lowers `VerifiedHirModule`, builds and independently verifies Built MIR, and
commits all staged repositories and vectors together. Unsupported or incomplete
source facts fail closed with typed source diagnostics, operational failures, or
compiler incidents as appropriate and publish nothing from the stage.

AST emission is available after verified parsing. `compile --check` and
`zomc build` complete after the frontend reaches verified Built MIR without
emitting a native artifact. Dispatch emission consumes only verified dispatch
facts after a successful check. With the LLVM backend enabled, the admitted
native backend emits PIC ELF or Mach-O objects for a verified target.
`zomc run` links the admitted entry with the C runtime archive and inspects,
publishes and executes the resulting image on a matching host.

`CompilerSession::executeBuildScripts()` can verify and install build results,
but `zomc` does not call it. A package that requires build-script results cannot
reach finalized roots through the CLI and fails closed during package-session
preparation. Packages with directly available roots do not require that API.

## 4. Ownership And Freeze Boundaries

| Data | Owner | Publication rule |
|---|---|---|
| Package resolution memory, request, graph, snapshots, build plan, and results | `CompilerSession` | installed atomically before parsing; snapshots explicitly finalized |
| Source bytes | `SourceManager` | immutable source snapshots bind bytes, length, and digest before parser promotion |
| Compiler AST and retained tokens | `CanonicalParsedSource` and `VerifiedParsedModule` | structurally schema-verified, bound to immutable source bytes, and retained by the parse capability |
| Tooling lexemes, construction events, and recovery | `RecoverableSyntaxTree` | explicitly requested, byte-partition verified, and available for clean AST replay through `ParseSyntaxVerifier` |
| Query inputs and memos | `CompilerSession` and `QueryDatabase` | generated descriptor identity; complete input transactions; immutable snapshots; semantic red-green memos; retained revision-local capability leases; base mutations remove definition-authority readiness before complete replacement |
| Semantic context and identity registries | `CompilerSession` | one brand and one registry family; handles are context and slot checked |
| Semantic types | `SemanticTypeStore` | one append-only store; only store-bound `canonicalizeClosed()` may create an internable payload |
| Module dependencies | `VerifiedModuleGraph` | one complete immutable graph and requester-filtered views |
| Binding facts | `VerifiedBindingOutput` | metadata and export surface publish together after independent verification |
| Checker facts and interfaces | checked-fact repository and `CompilerSession` | independently verified canonical revisions staged for all modules, then committed together |
| Borrow evidence | borrow-evidence repository | verified complete local/imported inventory and branded lease; committed with checked results |
| CheckedModule, HIR, and Built MIR | `CompilerSession` | exact lineage to binder/checker/evidence revisions; no partial publication on failure |
| Target facts | `TargetRegistrySnapshot` and verified package input | target selection is verified before session installation |

Semantic type admission requires the package, crate, source-file, module,
definition, and impl registries to be frozen. It validates every child
`SemanticTypeId` and `DefId` against the store context, slot, and definition
kind before computing canonical bytes. `SemanticTypeStore::intern()` accepts
only a `CanonicalTypeData` capability created for that store and registry
family.

## 5. Determinism And Concurrency

The production session is deterministic and phase-ordered:

- parse/discovery worklists sort complete canonical source keys;
- identity registries freeze canonical keys before public handles are used;
- module graph records and edges use canonical encodings and revisions;
- tracked input transactions publish exact root sets, and query snapshots
  validate presence-aware dependencies without tombstones;
- active-definition authority replacement is complete and atomic, and
  named-item and owner projection query keys and canonical values are
  independent of worker execution order;
- query descriptor identity comes from the generated inventory, while
  single-flight joins and parallel groups retain canonical dependency order;
- binding runs in dependency order and consumes immutable dependency surfaces;
- binder source failures are constructed deterministically, and identity and
  binder invariant facts are ordered and grouped before rendering; and
- canonical type storage and evidence repositories are append-only; and
- checked facts, interfaces, HIR, and Built MIR use canonical revisions and
  atomically ordered module vectors.

The current `CompilerSession` sequences parse/discovery and binding publication
deterministically and owns a four-worker scheduler for query dependency groups.
No public API promises parallel module publication, reusable incremental
compilation across separate sessions, or concurrent mutation of session
publications.

## 6. IR And Backend Boundary

`compiler/target` owns the immutable target registry. It defines canonical
target features, specifications and digests, registered target profiles and
registry revisions, and verified target selection for package-session admission.

`compiler/artifact` owns host execution profiles, toolchain discovery, link
planning, and executable publication. `compiler/ir` owns common IR identity,
failure, and diagnostic-fact projection contracts. It defines closed source,
identity, capability, and invariant failure branches, and projects failures to
source-backed diagnostics, compiler incidents, or operational failures.

`zomc` registers the host profile and the x86-64 and AArch64 profiles for
Linux and macOS. `VerifiedTargetSelection` binds the registry revision and
semantic projection. The LLVM translator also checks the explicit target data
layout before admitting the module.

Semantic HIR and Built MIR are production, session-published internal
representations with independent verifiers and exact codec oracles. The
ownership rail produces facts and `VerifiedExecutableMir`
for admitted shapes; Built MIR in that profile feeds the partial backend. The
LIR structural verifier checks the admitted module. The backend uses the
verified target for LLVM translation and object emission. The CLI orchestrates
host linking, recoverable publication and execution. [LIR and its backend
consumers](ir/lir.md)

## 7. Diagnostics

The `.def` registries are authoritative. The registered families are:

| Family | Codes | Purpose |
|---|---|---|
| Parse | sparse `ZOM2001-ZOM2105` | lexer, parser, grammar, modifier, and module-scope syntax |
| Binder and module | sparse `ZOM3001-ZOM3028` | names, scopes, imports, exports, visibility, and module paths |
| Checker | sparse `ZOM4001-ZOM4092` | semantic, constant, borrow-surface, and marker-interface diagnostics |
| IR and backend capability | sparse `ZOM6009-ZOM6011` | source-backed target capability and generic-instantiation failures |
| Package | sparse user-actionable entries in `ZOM7000-ZOM7999` | manifests, resolution, materialization, build scripts, and notes |
| Compiler incidents | no public diagnostic allocation | registered internal package, identity, Binder, Checker, dispatch, IR, interface, module-graph, and diagnostics-pipeline failures |

`ZOM9900-ZOM9999` is unassigned. The request-local collector seals canonical
facts and exact source or document provenance before atomic materialization. An
immutable policy view feeds terminal and IDE consumers. Compiler invariants use
the bounded incident rail, while allocation, I/O, external-process, and
unavailable-resource failures remain operational failures. See [Diagnostics
Architecture](diagnostics.md).

## 8. Verification

The merge-ready verification set is:

- `cmake --preset sanitizer`;
- `cmake --build --preset sanitizer`;
- `ctest --preset default --output-on-failure`;
- `python3 scripts/check-format.py`;
- `python3 scripts/check-rfc.py`;
- `python3 scripts/generate-query-descriptor-schema.py --check`;
- `bash scripts/run-repo-lint.sh` (build-free source/artifact policy, spec
  drift, and generated-file freshness checks, including their self-tests); and
- `git diff --check`.

Passing this set proves the implemented boundaries named above. Ownership
analysis and executable MIR are covered for the admitted constructor set; the
LIR, LLVM, object-emission, link and execution gates exercise the admitted
slice. Cross-target object tests inspect emitted files independently of host
execution. General ownership and ABI coverage remain open.
