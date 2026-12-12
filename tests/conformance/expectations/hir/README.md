# HIR Expectations

Use the corpus-relative path and replace the `.zom` suffix with `.check`.
Package checks can also reuse sources under `tests/integration/` through
`%repo`. Keep the fixtures in their existing source directories.

```text
// RUN: %zomc compile --dump-hir %corpus/<chapter>/<case>.zom > "%t" 2>&1
// RUN: %FileCheck "%s" --input-file "%t"

// CHECK: zom.hir
// CHECK: function h{{[0-9]+}}
// CHECK: block h{{[0-9]+}}
```

Add checks for the operations, types, and producer-to-consumer relationships
that the fixture exercises. Use a separate dump and check prefix for Built MIR
or dispatch when those artifacts add coverage. Capture ordinals with named
variables for relationships and match digests with regexes. Keep assertions
independent of host paths, target identities, and canonical hex encodings.

Keep the compiler invocation on its own unnegated `RUN` line so lit checks its
exit status. Use positive `CHECK:` assertions on the emitted artifact. Omit
negative FileCheck assertions for compiler diagnostics.

For a single-source fixture, pass the `--dump-mir` output and source path to
`tests/tools/decode-built-mir.py` to check typed operands, calls, and control
flow. Match the rendered function count and nonzero record sizes alongside
the operations exercised by the fixture.
