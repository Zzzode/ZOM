# Core Distribution Digest Carrier: Decision Record

Date: 2026-11-20. Status: decided and implemented 2026-11-21 (step 6).
Branch: `rfc0060-task-runtime`, local only. The check-in is
`core/SHA256SUMS`, materialized and installed through
`cmake/utils/core-library.cmake`, and verified by
`tests/cmake/verify-core-source-install.cmake`.

## Question

No distribution digest mechanism exists in the tree (grep for
`SHA256SUMS` and `distribution_digest` returns nothing). The step-6
core distribution needs a carrier that records per-source hashes so the
materialized and installed core can be recomputed and verified. The
authorization constrains the choice to two carriers:

1. A `[distribution]` table in the core `Zom.toml`.
2. A sibling checksum manifest next to the core sources.

## Decision

Use a sibling checksum manifest, `core/SHA256SUMS`, in the standard
sha256sum text form:

```
<lowercase hex sha256>  <distribution-relative path>
```

One line per core source file, sorted ascending by the relative path
(two ASCII spaces between hash and path, no leading `*` binary marker).
The manifest covers every file the core package ships: `Zom.toml`,
`src/core.zom`, and each `src/core/*.zom`. It does not list itself.

## Rationale

### Why not a `[distribution]` table in Zom.toml

The manifest parser is strict and shared by every package, not just
core. `validateTopLevel` rejects any table outside the fixed
`isAllowedTopLevel` set with `ManifestIssue::UnknownTable`
(`compiler/driver/package/manifest-parser.cc:34-38,94-101`). Adding
`[distribution]` therefore requires:

- a new allowed top-level key and a dedicated table validator;
- a new `NormalizedManifest` field and its parse path;
- any normalized-manifest codec and test updates that follow the
  schema.

That widens a protected package-manifest contract used by every user
project to serve a core-specific integrity need. It also conflates two
concerns: the manifest declares the package (name, edition, targets),
while a digest is evidence about the shipped bytes.

### Why the sibling manifest fits

- Zero manifest-schema change. `SHA256SUMS` is an ordinary data file
  read by a dedicated verifier, so user package parsing is untouched.
- The hashing primitive already exists
  (`identity::sha256` in `compiler/identity/crypto/sha256.h`), and the
  install test already computes per-file hashes with CMake
  `file(SHA256 ...)` in
  `tests/cmake/verify-core-library-install-consumer.cmake`, so the
  tooling pattern is established.
- Sorted relative paths make the file byte-stable across machines and
  reproducible from one fixed command; the standard sha256sum layout is
  also diffable and human-auditable.
- Integrity evidence sits beside the bytes it describes and is copied
  through the same build-tree materialization and install steps as the
  sources, so it cannot drift out of the distribution layout silently.

## Reproduction and verification

Record (build-time or a checked-in generation step), run from the
`core/` package root so paths are distribution-relative, sorted, and
restricted to the actually installed set (`Zom.toml` plus everything
under `src/`; `README.md` is not installed and must not be listed):

```
( printf '%s\n' Zom.toml; find src -type f -print ) \
  | LC_ALL=C sort | xargs sha256sum > SHA256SUMS
```

Verification (compiler runtime or a CMake test):

1. Read `SHA256SUMS`; reject duplicate paths, empty hashes, non-hex
   hashes, absolute paths, or any path escaping the core root.
2. For each line, hash the present file with `identity::sha256` and
   compare to the recorded digest; a missing file or a byte mismatch
   fails.
3. Enumerate the shipped source set independently and require it to
   match the manifest path set exactly, so an added or deleted source
   cannot pass verification.

The existing exact-file-set assertions in the two install CMake
scripts already cover the "no extra or missing file" half; the new
verifier adds the byte-equality half at runtime.

## Honest scope boundary

A checksum file shipped inside the distribution detects corruption,
incomplete installs, and build drift. It does not provide adversarial
tamper-evidence: an attacker who can replace the sources can also
replace the manifest. Signed, externally anchored trust is a separate
design and is explicitly out of scope for this slice.

## Implementation (2026-11-21)

- `core/SHA256SUMS` is checked in and regenerated with the exact
  reproduction command above from the `core/` package root.
- `cmake/utils/core-library.cmake` materializes the manifest into the
  build tree and installs it next to `Zom.toml`; the custom command
  depends on it so an edited source or manifest re-runs the copy.
- `tests/cmake/verify-core-source-install.cmake` adds a runtime
  verifier. It parses every line against the fixed
  `<64 lowercase hex>  <path>` shape, rejects malformed lines, absolute
  or `..`-escaping paths, and duplicate paths, hashes each named file
  with CMake `file(SHA256 ...)` and requires a byte-exact match, then
  independently globs the installed core set (excluding the manifest
  itself) and requires its path set to equal the manifest's. A missing,
  extra, or altered file therefore fails the install test.
- The consumer install script globs only `src/`, so the manifest at the
  core root is outside its exact-file-set assertion and needs no change.
- `core-source-install-layout` and `core-library-install-consumer` both
  pass with the digest present, proving the checked-in manifest matches
  the shipped bytes and the installed file set.
