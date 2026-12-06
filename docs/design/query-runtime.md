# Incremental Query Runtime

## Authority And Status

Owner: `module-system`

Required technical reviewers: `runtime-memory`, `verification`, and the owner
of every descriptor family changed by a patch.

This page describes the in-process compiler query runtime. The production
paths below use the generated descriptor inventory, immutable input revisions,
red-green dependency validation, retained capability leases, and per-revision
admission of complete compilation contexts. Both the batch compiler and the
IDE evaluate queries through the same snapshot API.

## Audience And Outcome

This page is for contributors adding or changing a compiler query. After
reading it, a contributor should be able to:

- choose the correct descriptor kind;
- add a descriptor without inventing runtime identity or registration order;
- perform only tracked reads from a provider;
- understand when a memo is reused, recomputed, or rejected;
- preserve capability lifetime and final-snapshot admission; and
- select the native tests and gates required for the change.

## Mental Model

The runtime is a revisioned dependency graph. A descriptor declares one
operation. Its canonical key identifies one graph node. A snapshot fixes the input revision observed by a demand. Memo stamps and
input validity ranges select the data visible at that revision. Providers can reach other
nodes only through their query context, so every dependency needed for reuse
is recorded.

```mermaid
flowchart LR
    I["Generated descriptor inventory"] --> D["QueryDatabase"]
    T["Committed input transaction"] --> S["Immutable QuerySnapshot"]
    D --> S
    S --> E["Demand evaluator"]
    E --> P["Descriptor provider"]
    P --> V["Independent verifier"]
    V --> M["Memo or capability memo"]
    M --> L["Typed result or capability lease"]
    P --> R["Tracked child reads"]
    R --> E
```

The central invariant is that a provider cannot publish a reusable result
whose authority was read outside `QueryContext` or
`CapabilityQueryContext<Descriptor>`.

## Terminology

| Term | Meaning |
|---|---|
| Descriptor inventory | The generated, target-specific ordered set of legal input, semantic, and capability descriptors |
| Descriptor | A compile-time declaration of key shape, metadata, provider, verifier, and any capability failure alternatives |
| Database revision | The process-local ordinal of one committed explicit-input root |
| Snapshot | An immutable lease on one database revision |
| Canonical query key | Inventory ordinal, SHA-256 fingerprint, and retained canonical key bytes |
| Semantic query | A canonical value, absence, or semantic-failure computation eligible for red-green reuse |
| Capability query | A verified immutable object returned through a retained `QueryCapabilityLease` |
| Dependency group | One sequential dependency or one explicitly parallel, canonically recorded set |
| Complete-context admission | A verified authority attached to a captured revision. Descriptors marked `FinalSealedSnapshot` require this authority. |

## Current Model

### Descriptor inventory and registration

`query-descriptor-schema.def` is the production inventory source. It currently
contains 73 contiguous rows: 37 semantic, 13 capability, 22 ordinary inputs,
and one complete-context input. Each row fixes:

- the inventory ordinal;
- complete C++ descriptor type;
- literal name and domain;
- descriptor kind and role;
- reuse, retention, durability, and admission policies; and
- the owning path family.

`generate-query-descriptor-schema.py` validates the schema and generates the
target-bound inventory and `QueryDescriptorInventoryBinding<Descriptor>`
specializations. Translation units using those specializations explicitly
include `query-descriptor-inventory.generated.h`. The `query` target exports
the production header's build directory and orders consumers after generation.
The query-runtime tests select their inventory from a private build directory.
`QueryDatabase` receives the immutable inventory at construction.
`registerDescriptor<Descriptor>()` then proves that the descriptor's literal
metadata and callback shape match its generated row. The first snapshot or
input transaction closes registration.

Registration order never assigns identity. `QueryKindId` is the generated
inventory ordinal, and duplicate type, name, domain, row, or slot registration
is rejected.

### Inputs and revisions

An input transaction starts from an expected database revision and stages
operations by canonical key. Commit appends only the versions for affected input
keys and publishes the next revision atomically. An equal replacement retains
the prior `changedAt` revision. Erasure ends the previous version's validity
range. A retained snapshot keeps observing the input values valid at its own
revision. The hash indexes use the stable key digest to find a key and verify
the canonical bytes for collision detection.

`get<InputSpec>()` is a required read. Missing input produces
`MissingInput`. `probeInput<InputSpec>()` records explicit `Present` or
`Absent` state without turning absence into a failure. Probe dependencies are
sequential and are not legal inside a parallel dependency group.

### Semantic evaluation and red-green reuse

A semantic descriptor supplies canonical key and value codecs, a provider, and
an independent verifier. The evaluator first checks cancellation, cycles, an
exact memo, and an existing single flight.

A prior semantic memo is green when either:

1. the durability fast path proves that no input at or above its minimum
   durability changed after `verifiedAt`; or
2. every required dependency still has the recorded `changedAt` and any
   recorded capability fingerprint still matches. A probed input must also
   retain its recorded presence alternative.

If the memo is green, the runtime reuses its value and dependency groups at the
new snapshot revision. If validation fails, the provider and verifier run
again. A byte-equal result with a compatible minimum durability is backdated
to the prior `changedAt`; a changed result receives the current revision.

```mermaid
sequenceDiagram
    participant C as Caller
    participant D as QueryDatabase
    participant P as Provider
    participant V as Verifier
    participant M as Memo
    C->>D: demand key at revision A
    D->>P: evaluate with tracked context
    P-->>D: candidate and dependencies
    D->>V: verify candidate
    V-->>D: verified
    D->>M: publish value and metadata
    C->>D: demand key at revision B
    D->>M: validate durability and dependencies
    alt green
        M-->>C: reuse at revision B
    else invalidated
        D->>P: recompute and verify
        D-->>C: backdated equal or changed value
    end
```

### Retained capabilities

A capability descriptor provides an immutable candidate, a structural
verifier, and a closed list of source or key rejection types. The evaluator
retains the verified object, its original arena, and the capability leases
needed to interpret it. A demand lease reports the requested revision and
exposes the originating arena revision separately.

A green result reuses the same process-local publication. A recomputed
capability has a new publication fingerprint for its query key. The
fingerprint is a generation stamp, so dependency validation can stop without
reconstructing or encoding an object. Capability rejections retain an
immutable typed payload under the same dependency validation rules. Runtime
failures remain transient.

The batch compiler and IDE both demand `ParseSourceQuery`. A successful parse
shares the immutable AST and original source buffer. The verifier checks
source identity, content, options, AST schema, and diagnostic ownership. A
syntax rejection retains its diagnostic facts and the byte provenance created
by that parse. Session and IDE materializers read those retained ranges.

The driver owns module graph orchestration. Binder owns skeleton, owner-body,
and verified bound-module materialization under `compiler/workspace/materialization`.
Checker owns the bound-module projection under `compiler/checker`.

### Complete-context admission

`sealInputs()` verifies the exact complete-context authority in a captured
snapshot and attaches the resulting admission to that snapshot state. It
performs query evaluation outside the database input lock.
`admitFinalSnapshot()` verifies the database, revision, roots, and proof
before returning a `SealedQuerySnapshot`. Nested demands inherit the typed
admission.

Each revision may be admitted independently while input transactions continue.
An older admitted handle keeps its original inputs and authority after a
commit. `CompilerSession` verifies its batch context in the frontend
coordinator. The IDE can continue publishing source edits through the same
input transaction and snapshot types.

### Concurrency, cancellation, and ordering

Exact memo hits acquire shared access and increment the revision's atomic
reuse counter. Versioned memo records share immutable payloads and dependency
groups. Telemetry is collected and sorted on request.

Equal key-and-revision demands join one flight. The requester that owns the
flight evaluates the provider. Joiners wait for completion or cancellation
notifications. A requester can cancel its own wait. The shared evaluation is cancelled
when every interested requester cancels.

Providers may create an explicit parallel dependency group. Results preserve
caller key order, while recorded dependencies use canonical query-key order.
The caller may claim pending tasks in its own group if worker threads are
occupied. A group entered on a pool worker evaluates its required synchronous
queries and rejects nested parallel groups. Direct
cycles and cross-worker wait cycles publish no memo. Cancellation before
publication also publishes no value, capability, or dependencies.

## Invariants

1. Database identity is a retained, unforgeable, process-local token. It is not
   serialized or derived from a counter or address.
2. Descriptor identity comes only from the generated inventory.
3. A canonical key retains both its fingerprint and complete bytes; a digest
   collision is a runtime failure, not equality.
4. Providers read inputs and child queries only through their tracked context.
5. Semantic candidates publish only after independent verification.
6. Capability candidates and rejections use descriptor-owned contracts.
7. A capability lease retains every resource needed to interpret its object.
8. Final-sealed providers run only with matching database, revision, context
   key, and witness admission.
9. Cancellation, cycles, verifier disagreement, and runtime invariant failures
   publish no memo.
10. Database destruction and move assignment require every snapshot, context,
    transaction, and retained borrower to be gone.

## Implementation Map

| Responsibility | Production entry points |
|---|---|
| Core data model and result algebra | `compiler/query/query-types.h`, `query-types.cc` |
| Evaluation, snapshots, transactions, sealing, and telemetry | `compiler/query/query-database.h`, `query-database.cc` |
| Production inventory | `compiler/query/query-descriptor-schema.def` |
| Inventory generation | `scripts/generate-query-descriptor-schema.py` |
| Production database construction and registration | `compiler/driver/session/compiler-session.cc` |
| Production parse capability | `compiler/parser/query/parse-source-query.h`, `parse-source-query.cc` |
| Binder identity and provenance descriptors | `compiler/workspace/query/binding/named-identity-inventory-query.h`, `named-identity-inventory-query.cc`, `named-item-query.h`, `named-item-query.cc`, `workspace-owner-body-query.h`, `workspace-owner-body-query.cc` |
| Complete-context authority input | `compiler/workspace/query/module-graph/module-graph-query-input.h`, `module-graph-query-input.cc` |

## Failure, Safety, And Resource Boundaries

Input mutation and final sealing use closed failure sets. Demand-time runtime
failures distinguish registration, key encoding, missing input, provider,
verifier, cycle, cancellation, fingerprint, invariant, final-admission, and
allocation failures.

Canonical descriptor codecs must reject malformed and trailing bytes. The
inventory generator rejects non-contiguous ordinals, duplicate identities,
invalid domains, illegal policy combinations, and any second complete-context
authority. Capability rejection envelopes carry the generated descriptor ordinal and
a verified, typed payload.

The query engine is in-process and memory-resident. It has no persisted cache,
network input, cross-process identity, or stable external wire format.
Descriptor-specific canonical formats own their byte and element limits.

## Inspection And Debugging

`QuerySnapshot` exposes project-internal inspection surfaces:

- `metadata<Descriptor>(key)` for `verifiedAt`, `changedAt`, and minimum
  durability;
- `dependencies<Descriptor>(key)` for sequential and parallel groups;
- `events()` for execution, reuse, recomputation, cancellation, cycles,
  verifier rejection, joined flights, and eviction;
- `keyFingerprint<Descriptor>(key)` for canonical identity checks; and
- `hasRetainedValue()` for the presence of a retained current or earlier
  publication. Use `metadata()` or perform a demand to determine validity at
  the requested revision.
- `evictValue()` for an evictable semantic memo.

The primary native commands are:

```bash
ctest --preset default -R '^query-(database|red-green|capability|concurrency|eviction|observability)-test$' --output-on-failure
python3 scripts/generate-query-descriptor-schema.py --check
python3 scripts/generate-query-descriptor-schema.py --self-test
bash scripts/run-repo-lint.sh
```

Use the committed Release benchmark protocol for performance claims. A noisy
run or metadata mismatch is not comparison evidence.

## Extension Workflow

To add or change a query:

1. Add or replace its row in `query-descriptor-schema.def`. Keep ordinals
   contiguous and use one unversioned current name and domain.
2. Define the descriptor with literal metadata and exact key codecs.
3. For a semantic query, add canonical value codecs, a provider, and an
   independent verifier.
4. For a capability query, add the capability type, structural verifier,
   closed failure list, and independent failure contracts.
5. Register the descriptor from its owning subsystem before the database
   publishes a snapshot.
6. Demand it from a real production consumer when the feature is intended to
   be production-reachable.
7. Add native success, malformed key/value, provider-verifier disagreement,
   dependency, invalidation, cancellation, and applicable admission tests.
8. Run generation, descriptor architecture, incremental-query architecture,
   sanitizer, format, and full relevant native gates.

Do not edit a generated inventory, choose a runtime ordinal, read session state
from a provider, add an alternate registration path, or retain an earlier
descriptor beside its replacement.

## Evidence Map

| Claim | Native evidence |
|---|---|
| Inventory identity and registration closure | `query-database-test`, descriptor generator check and self-test, descriptor architecture check and self-test |
| Input transactions and presence tracking | `query-database-test` |
| Red-green reuse and backdating | `query-red-green-test` |
| Capability publication, leases, failures, and final admission | `query-capability-test` |
| Single flight, cancellation, cycles, and parallel groups | `query-concurrency-test` |
| Retention and eviction | `query-eviction-test` |
| Deterministic telemetry | `query-observability-test` |
| Binder final-sealed success and rejection matrix | `active-definition-authority-session-test` |
| Forbidden construction, observation, copying, and decoder access | `query-runtime-negative-compile-*` CTests |
| Release performance | `scripts/run-incremental-query-benchmarks.py` with the committed corpus and exact-metadata baseline catalog entry |

## Known Gaps

- The source-backed core-library program installs most of its stable and
  capability family; completeness is tracked against RFC 0025 rather than this
  note.
- There is no persisted or cross-session query cache: `ReuseClass::Persisted`
  has no descriptor rows and there is no disk cache code.
- Query telemetry is available through in-process snapshot inspection; there
  is no user-facing query graph dump.
- The batch frontend admits a complete compilation context. IDE source
  queries use ordinary snapshots. Checker and IR stages still run under
  the session coordinators.
- a descriptor kind, inventory row, policy, or registration rule changes;
- input transaction, revision, durability, or presence semantics change;
- memo validation, equality, backdating, eviction, or dependency grouping
  changes;
- capability ownership, witness, failure alternatives, or admission changes;
- final-seal construction or production session adoption changes;
- cancellation, cycle, flight, or parallel scheduling changes;
- an inspection surface, architecture gate, benchmark, or native test changes;
  or
- a known gap becomes production-reachable or is removed.
