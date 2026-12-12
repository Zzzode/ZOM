# ZomLang Conformance Tests

`conformance/` is the language conformance source and runner area. It has one
source corpus and separate runner-specific expectations.

## Layout

```text
conformance/
|-- corpus/            # Pure .zom source fixtures, grouped by spec chapter
|-- expectations/      # Runner-specific oracle files
|   |-- ast/
|   |-- binder/
|   |-- diagnostics/
|   |-- e2e/
|   |-- grammar/
|   `-- hir/
`-- runners/           # Executable runner glue registered with CTest
    |-- ast/
    |-- binder/
    |-- diagnostics/
    |-- e2e/
    |-- grammar/
    `-- hir/
```

Source files must not contain runner-specific directives such as `RUN`,
`CHECK`, `Expected`, or `ExpectedDiagnostic`. Those belong in the matching
expectation file.

## Runner Layers

| Layer | CTest label | Source | Oracle |
|---|---|---|---|
| Grammar | `conformance-grammar` | `corpus/**/*.zom` | `expectations/grammar/**/*.yml` |
| AST | `conformance-ast` | `corpus/**/*.zom` | `expectations/ast/**/*.check` |
| Diagnostics | `conformance-diagnostics` | Rejected `corpus/**/*.zom` | `expectations/diagnostics/**/*.check` |
| HIR artifacts | `conformance-hir` | Accepted corpus fixtures and existing integration packages | `expectations/hir/**/*.check` |
| Parser coverage | `parser;coverage;specification` | `docs/spec/chapters/17-grammar-reference.md` | `compiler/parser/parser-coverage.yml` |

Reuse existing source fixtures when adding a new layer. HIR artifact checks can
also reuse an integration package when testing its frontend output.

When a rejected fixture becomes valid, delete its `diagnostics/` expectation
and add an oracle under `hir/` that runs the compiler and positively checks
the relevant HIR or Built MIR operations. Use semantic fields and relationships
that hold across host targets. The `conformance-expectations-hygiene` test
enforces the diagnostic and artifact expectation contracts.

The parser coverage guard maps every grammar production in
`17-grammar-reference.md` to the parser function that owns it. The guard checks
that no grammar production is unmapped, no stale production remains in
`parser-coverage.yml`, mapped parser functions exist, lexical productions are
marked lexical, and optional AST/test references point to real repository
artifacts.

The AST runner registers a coverage guard that requires every
`corpus/**/*.zom` source to have a same-relative-path
`expectations/ast/**/*.check` oracle. For sources that also have a grammar
oracle, the same guard enforces the grammar verdict: `expected: ACCEPT` must
map to a normal AST `RUN:` line, and `expected: REJECT` must map to `RUN: !`.
AST-only legacy checks and format-contract checks that intentionally do not
have a same-relative-path grammar oracle must be allowlisted in
`tools/check-ast-coverage.py`.

## Chapter Directories

The corpus is grouped by spec chapter:

```text
02-lexical/
03-types/
04-expressions/
05-statements/
06-declarations/
07-patterns/
08-adt/
09-interfaces/
11-error/
12-generics/
13-modules/
15-concurrency/
16-attributes/
20-ffi/
```

Use nested construct directories only when they clarify the source fixture. Do
not create runner-owned source trees.
