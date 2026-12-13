# ZomLang Conformance Tests

`conformance/` is the language conformance source and runner area. It has a shared
source corpus, runner-specific expectations and local lit inputs.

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
| Grammar | `conformance-grammar` | Corpus sources with grammar oracles and all diagnostics, HIR and AST `Inputs/*.zom` | Grammar YAML and the local input rules below |
| AST | `conformance-ast` | Corpus and AST inputs | `expectations/ast/**/*.check` |
| Diagnostics | `conformance-diagnostics` | Rejected corpus and diagnostic inputs | `expectations/diagnostics/**/*.check` |
| HIR artifacts | `conformance-hir` | Accepted corpus fixtures, HIR inputs and existing integration packages | `expectations/hir/**/*.check` |
| Parser coverage | `parser;coverage;specification` | `docs/spec/chapters/17-grammar-reference.md` | `compiler/parser/parser-coverage.yml` |

Reuse existing source fixtures when adding a new layer. HIR artifact checks can
also reuse an integration package when testing its frontend output.

For local diagnostic and HIR fixtures, pair `Inputs/<stem>.zom` with
`<stem>.check` in the directory containing `Inputs`. A `RUN:` command in that
check must compile `%S/Inputs/<stem>.zom` with `%zomc compile`. The hygiene
test checks both the pair and its source argument.

The [grammar runner](runners/grammar/README.md) parses all local inputs in
the same batch as the grammar corpus. HIR inputs must parse. A diagnostic
or AST input must parse unless its paired check asserts a lexer or parser
error (`Error [ZOM1xxx]` or `Error [ZOM2xxx]`), in which case ANTLR must
reject it. AST inputs without a paired check must parse. Integration
packages are outside this grammar gate.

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
