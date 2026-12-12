# HIR Conformance Runner

`conformance-hir` runs frontend artifact oracles from
`tests/conformance/expectations/hir` with lit and FileCheck. The runner exposes
`%zomc` through the package wrapper, `%corpus`, `%repo`, and `%FileCheck`.
Per-test outputs live under the CMake build directory in `lit-exec/hir`.
Coverage builds write `coverage/hir-lit-%4m.profraw` alongside the other
profiles collected by the `coverage` target.

Sanitizer builds limit lit workers to the available logical processors,
with a cap of four on Linux and eight on other hosts. The Linux cap matches
the Ubuntu sanitizer workflow's CTest parallelism. CTest reserves the same
number of processor slots as the runner starts.

```bash
ctest --preset default -L conformance-hir --output-on-failure
cmake --build --preset sanitizer --target check-conformance-hir
```
