# HIR Conformance Runner

`conformance-hir` runs frontend artifact oracles from
`tests/conformance/expectations/hir` with lit and FileCheck. The runner exposes
`%zomc` through the package wrapper, `%corpus`, `%repo`, and `%FileCheck`.
Per-test outputs live under the CMake build directory in `lit-exec/hir`.
Coverage builds write `coverage/hir-lit-%4m.profraw` alongside the other
profiles collected by the `coverage` target.

```bash
ctest --preset default -L conformance-hir --output-on-failure
cmake --build --preset sanitizer --target check-conformance-hir
```
