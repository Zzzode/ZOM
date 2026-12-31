#!/usr/bin/env python3
"""Verify dynamic module-initialization native object and runtime behavior.

The driver compiles and links a two-module package with runtime-initialized
mutable bindings through the public `zomc` CLI. It checks:

- hidden external `zom.module.init.<sha256>` symbols per dynamic module,
- a unique root `zom.module_init` coordinator and external cross-object calls,
- writable module-global storage symbols,
- no constructor sections, global ctors, trace helpers, or init-array data,
- byte-identical default objects across opposite source discovery orders,
- runtime success and RFC 0046 single-line panic-101 fault injection,
- zero-dynamic compatibility objects without a coordinator.
"""

from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import tempfile
from pathlib import Path

PACKAGES = Path(__file__).resolve().parent.parent / "integration"
DYNAMIC_PACKAGE = PACKAGES / "module-init-native"
CONST_ONLY_PACKAGE = PACKAGES / "module-init-const-only"
FORBIDDEN_SECTIONS = (
    ".init_array",
    "__mod_init_func",
    ".ctors",
    "__TEXT,__mod_init_func",
)
INIT_PREFIX = "zom.module.init."
FLOAT_NEGATION_MANIFEST = """[package]
name = "module_init_float_negation"
version = "1.0.0"
edition = "2026"

[[bin]]
name = "module_init_float_negation"
path = "src/main.zom"
"""
FLOAT_NEGATION_SOURCE = """module module_init_float_negation;

const const_zero64: f64 = 0.0;
const const_negated64: f64 = -const_zero64;
const const_negative_zero64: f64 = -0.0;
const const_positive64: f64 = -const_negative_zero64;
const const_zero32: f32 = 0.0;
const const_negated32: f32 = -const_zero32;
const const_negative_zero32: f32 = -0.0;
const const_positive32: f32 = -const_negative_zero32;

mut zero64: f64 = 0.0;
mut negated64: f64 = -zero64;
mut negative_zero64: f64 = -0.0;
mut positive64: f64 = -negative_zero64;
mut zero32: f32 = 0.0;
mut negated32: f32 = -zero32;
mut negative_zero32: f32 = -0.0;
mut positive32: f32 = -negative_zero32;

fn main() -> i32 {
  let one64: f64 = 1.0;
  let reference64: f64 = 0.0;
  let one32: f32 = 1.0;
  let reference32: f32 = 0.0;
  let local_zero64: f64 = 0.0;
  let local_negated64: f64 = -local_zero64;
  let local_negative_zero64: f64 = -0.0;
  let local_positive64: f64 = -local_negative_zero64;
  let local_zero32: f32 = 0.0;
  let local_negated32: f32 = -local_zero32;
  let local_negative_zero32: f32 = -0.0;
  let local_positive32: f32 = -local_negative_zero32;
  if (one64 / negated64 >= reference64) { return 1; }
  if (one64 / positive64 <= reference64) { return 2; }
  if (one32 / negated32 >= reference32) { return 3; }
  if (one32 / positive32 <= reference32) { return 4; }
  if (one64 / const_negated64 >= reference64) { return 5; }
  if (one64 / const_positive64 <= reference64) { return 6; }
  if (one32 / const_negated32 >= reference32) { return 7; }
  if (one32 / const_positive32 <= reference32) { return 8; }
  if (one64 / local_negated64 >= reference64) { return 9; }
  if (one64 / local_positive64 <= reference64) { return 10; }
  if (one32 / local_negated32 >= reference32) { return 11; }
  if (one32 / local_positive32 <= reference32) { return 12; }
  return 0;
}
"""


def clean_environment() -> dict[str, str]:
    environment = dict(os.environ)
    for key in list(environment):
        if key.startswith("ZOM_TEST_INIT_"):
            del environment[key]
    return environment


def run(
    command: list[str], environment: dict[str, str] | None = None
) -> subprocess.CompletedProcess[bytes]:
    return subprocess.run(
        command,
        env=environment,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        check=False,
    )


def copy_package(source: Path, destination: Path, reverse: bool) -> None:
    destination.mkdir(parents=True)
    shutil.copy2(source / "Zom.toml", destination / "Zom.toml")
    files = sorted((source / "src").glob("*.zom"), reverse=reverse)
    (destination / "src").mkdir()
    for path in files:
        shutil.copy2(path, destination / "src" / path.name)


def compile_objects(
    zomc: str,
    manifest: Path,
    package: str,
    output: Path,
    environment: dict[str, str] | None = None,
) -> None:
    output.mkdir(parents=True, exist_ok=True)
    result = run(
        [
            zomc,
            "compile",
            "--manifest-path",
            str(manifest),
            "--package",
            package,
            "--bin",
            package,
            "--emit=binary",
            "-O0",
            "-o",
            str(output),
        ],
        environment=environment,
    )
    if result.returncode != 0:
        raise RuntimeError(
            f"compile failed for {package}:\n"
            f"{result.stdout.decode('utf-8', 'replace')}"
            f"{result.stderr.decode('utf-8', 'replace')}"
        )


def nm_symbols(llvm_nm: str, object_path: Path, defined: bool) -> dict[str, str]:
    flag = "--defined-only" if defined else "--undefined-only"
    result = run([llvm_nm, flag, str(object_path)])
    if result.returncode != 0:
        raise RuntimeError(f"llvm-nm failed for {object_path}: {result.stderr!r}")
    symbols: dict[str, str] = {}
    for line in result.stdout.decode("utf-8").splitlines():
        fields = line.split()
        if len(fields) >= 2:
            symbols[fields[-1]] = fields[-2]
    return symbols


def elf_symbol_table(llvm_objdump: str, object_path: Path) -> list[tuple[str, str]]:
    result = run([llvm_objdump, "-t", str(object_path)])
    if result.returncode != 0:
        raise RuntimeError(f"llvm-objdump -t failed for {object_path}: {result.stderr!r}")
    symbols: list[tuple[str, str]] = []
    for line in result.stdout.decode("utf-8").splitlines():
        fields = line.split()
        if len(fields) >= 7 and len(fields[0]) == 16:
            symbols.append((fields[-1], " ".join(fields[5:-1])))
    return symbols


def section_names(llvm_objdump: str, object_path: Path) -> list[str]:
    result = run([llvm_objdump, "-h", str(object_path)])
    if result.returncode != 0:
        raise RuntimeError(f"llvm-objdump -h failed for {object_path}: {result.stderr!r}")
    names: list[str] = []
    for line in result.stdout.decode("utf-8").splitlines():
        fields = line.split()
        if len(fields) >= 2 and fields[0].isdigit():
            names.append(fields[1])
    return names


def expect(condition: bool, message: str) -> None:
    if not condition:
        raise RuntimeError(message)


def check_dynamic_objects(llvm_nm: str, llvm_objdump: str, output: Path) -> None:
    objects = {path.name for path in output.glob("*.o")}
    expect(
        objects == {"module_init_native.o", "module_init_native.base.o"},
        f"unexpected module objects: {sorted(objects)}",
    )
    root_path = output / "module_init_native.o"
    base_path = output / "module_init_native.base.o"
    root_defined = nm_symbols(llvm_nm, root_path, defined=True)
    root_undefined = nm_symbols(llvm_nm, root_path, defined=False)
    base_defined = nm_symbols(llvm_nm, base_path, defined=True)
    base_undefined = nm_symbols(llvm_nm, base_path, defined=False)
    root_table = elf_symbol_table(llvm_objdump, root_path)
    base_table = elf_symbol_table(llvm_objdump, base_path)
    root_init_symbols = [name for name, _ in root_defined.items() if name.startswith(INIT_PREFIX)]
    base_init_symbols = [name for name, _ in base_defined.items() if name.startswith(INIT_PREFIX)]
    expect(len(root_init_symbols) == 1, f"root initializer symbols: {root_init_symbols}")
    expect(len(base_init_symbols) == 1, f"base initializer symbols: {base_init_symbols}")
    for table, symbol in ((root_table, root_init_symbols[0]), (base_table, base_init_symbols[0])):
        matching = [flags for name, flags in table if name == symbol]
        expect(
            len(matching) == 1 and ".hidden" in matching[0],
            f"initializer symbol is not hidden: {symbol} {matching}",
        )
        expect(
            len(symbol) == len(INIT_PREFIX) + 64,
            f"initializer symbol does not carry a SHA-256 digest: {symbol}",
        )
    expect(
        base_init_symbols[0] in root_undefined,
        "root coordinator does not reference the dependency initializer",
    )
    expect(
        root_init_symbols[0] not in base_undefined and root_init_symbols[0] not in base_defined,
        "dependency object unexpectedly references the root initializer",
    )
    expect(
        root_defined.get("zom.module_init") == "T",
        f"root coordinator symbol mismatch: {root_defined.get('zom.module_init')}",
    )
    expect(
        "zom.module_init" not in base_defined and "zom.module_init" not in base_undefined,
        "dependency object must not reference the root coordinator",
    )
    for name in sorted(objects):
        path = output / name
        expect(path.stat().st_size > 0, f"empty module object: {name}")
        for section in section_names(llvm_objdump, path):
            expect(
                not any(forbidden in section for forbidden in FORBIDDEN_SECTIONS),
                f"forbidden section {section} in {name}",
            )
        defined = nm_symbols(llvm_nm, path, defined=True)
        undefined = nm_symbols(llvm_nm, path, defined=False)
        expect("llvm.global_ctors" not in defined and "llvm.global_ctors" not in undefined,
               f"llvm.global_ctors present in {name}")
        for symbol, kind in defined.items():
            expect(
                not symbol.startswith("zom_test_init_trace_"),
                f"default build referenced trace helper {symbol} in {name}",
            )
            if symbol.startswith("zom.global."):
                expect(
                    kind in ("b", "d"),
                    f"writable module global is not writable storage in {name}: "
                    f"{symbol} {kind}",
                )
        writable = [symbol for symbol in defined if symbol.startswith("zom.global.")]
        expected_writable = 6 if name == "module_init_native.base.o" else 2
        expect(
            len(writable) == expected_writable,
            f"expected {expected_writable} writable module globals in {name}, got "
            f"{sorted(writable)}",
        )



def compile_command(
    zomc: str, manifest: Path, package: str, output: Path, *, directory: bool = True
) -> list[str]:
    if directory:
        output.mkdir(parents=True, exist_ok=True)
    else:
        output.parent.mkdir(parents=True, exist_ok=True)
    return [
        zomc,
        "compile",
        "--manifest-path",
        str(manifest),
        "--package",
        package,
        "--bin",
        package,
        "--emit=binary",
        "-O0",
        "-o",
        str(output),
    ]


def read_trace_events(path: Path) -> list[dict[str, object]]:
    return [
        json.loads(line)
        for line in path.read_text(encoding="utf-8").splitlines()
        if line.strip()
    ]


def expect_failed_compile(result: subprocess.CompletedProcess[bytes], expected: bytes) -> None:
    combined = result.stdout + result.stderr
    expect(
        result.returncode != 0,
        f"compile unexpectedly succeeded: {combined.decode('utf-8', 'replace')}",
    )
    expect(
        expected in combined,
        f"compile failure did not report {expected!r}: {combined.decode('utf-8', 'replace')}",
    )


def check_trace_and_fault_seams(
    zomc: str,
    llvm_nm: str,
    root: Path,
    manifest: Path,
    const_manifest: Path,
    base_symbol: str,
    environment: dict[str, str],
) -> None:
    trace_output = root / "trace-output"
    trace_file = root / "dynamic-trace.ndjson"
    trace_environment = dict(environment)
    trace_environment["ZOM_TEST_INIT_TRACE"] = str(trace_file)
    compile_objects(
        zomc,
        manifest,
        "module_init_native",
        trace_output,
        environment=trace_environment,
    )
    events = read_trace_events(trace_file)
    for expected in (
        {"event": "gate:import:pass"},
        {"event": "gate:init:pass"},
        {"event": "plan:verified"},
        {"event": "coordinator:emit", "coordinator": "zom.module_init"},
    ):
        expect(expected in events, f"dynamic trace lacked {expected}: {events}")

    trace_directory = root / "trace-directory"
    trace_directory.mkdir()
    failing_trace_environment = dict(environment)
    failing_trace_environment["ZOM_TEST_INIT_TRACE"] = str(trace_directory)
    failing_trace = run(
        compile_command(zomc, manifest, "module_init_native", root / "failing-trace-output"),
        failing_trace_environment,
    )
    expect_failed_compile(failing_trace, b"initialization trace")

    const_trace_file = root / "const-trace.ndjson"
    const_trace_environment = dict(environment)
    const_trace_environment["ZOM_TEST_INIT_TRACE"] = str(const_trace_file)
    const_trace_result = run(
        compile_command(
            zomc,
            const_manifest,
            "module_init_const_only",
            root / "const-trace-output" / "module_init_const_only.o",
            directory=False,
        ),
        const_trace_environment,
    )
    expect(
        const_trace_result.returncode == 0,
        f"const-only trace compile failed: {const_trace_result.stderr!r}",
    )
    const_events = read_trace_events(const_trace_file)
    expect(
        {"event": "object:no-coordinator", "dynamicActions": 0, "coordinatorEmitted": False}
        in const_events,
        f"const-only trace lacked no-coordinator event: {const_events}",
    )

    for selector, action in (("module_init_native.base", "2"), (base_symbol, "2")):
        fault_environment = dict(environment)
        fault_environment["ZOM_TEST_INIT_FAULT_MODULE"] = selector
        fault_environment["ZOM_TEST_INIT_FAULT_ACTION"] = action
        compiled = run(
            compile_command(zomc, manifest, "module_init_native", root / f"fault-{selector}"),
            fault_environment,
        )
        expect(
            compiled.returncode == 0,
            f"fault selector {selector!r} failed: {compiled.stderr!r}",
        )

    for selector, action in (("base", "abc"), ("base", "4294967296"), ("missing", "2")):
        fault_environment = dict(environment)
        fault_environment["ZOM_TEST_INIT_FAULT_MODULE"] = selector
        fault_environment["ZOM_TEST_INIT_FAULT_ACTION"] = action
        failed = run(
            compile_command(zomc, manifest, "module_init_native", root / f"rejected-{selector}"),
            fault_environment,
        )
        expect_failed_compile(failed, b"fault")

    missing_action_environment = dict(environment)
    missing_action_environment["ZOM_TEST_INIT_FAULT_MODULE"] = "base"
    missing_action = run(
        compile_command(zomc, manifest, "module_init_native", root / "rejected-missing-action"),
        missing_action_environment,
    )
    expect_failed_compile(missing_action, b"fault")

    non_dynamic_environment = dict(environment)
    non_dynamic_environment["ZOM_TEST_INIT_FAULT_MODULE"] = "module_init_const_only"
    non_dynamic_environment["ZOM_TEST_INIT_FAULT_ACTION"] = "2"
    non_dynamic = run(
        compile_command(
            zomc,
            const_manifest,
            "module_init_const_only",
            root / "rejected-non-dynamic" / "module_init_const_only.o",
            directory=False,
        ),
        non_dynamic_environment,
    )
    expect_failed_compile(non_dynamic, b"dynamic actions")


def check_float_negation_runtime(
    zomc: str, root: Path, environment: dict[str, str]
) -> None:
    package = root / "float-negation"
    (package / "src").mkdir(parents=True)
    (package / "Zom.toml").write_text(FLOAT_NEGATION_MANIFEST, encoding="utf-8")
    (package / "src" / "main.zom").write_text(FLOAT_NEGATION_SOURCE, encoding="utf-8")
    for optimization in ("-O0", "-O2"):
        run_directory = root / f"float-negation-run-{optimization}"
        run_directory.mkdir()
        run_environment = dict(environment)
        run_environment["TMPDIR"] = str(run_directory)
        executed = run(
            [
                zomc,
                "run",
                "--manifest-path",
                str(package / "Zom.toml"),
                "--package",
                "module_init_float_negation",
                "--bin",
                "module_init_float_negation",
                optimization,
            ],
            environment=run_environment,
        )
        expect(
            executed.returncode == 0,
            f"float negation {optimization} returned {executed.returncode}: "
            f"{executed.stdout!r} {executed.stderr!r}",
        )
        expect(
            executed.stdout == b"" and executed.stderr == b"",
            f"float negation {optimization} wrote output: "
            f"{executed.stdout!r} {executed.stderr!r}",
        )


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--zomc", required=True)
    parser.add_argument("--llvm-nm", required=True)
    parser.add_argument("--llvm-objdump", required=True)
    arguments = parser.parse_args()
    zomc = str(Path(arguments.zomc).resolve(strict=True))
    llvm_nm = str(Path(arguments.llvm_nm).resolve(strict=True))
    llvm_objdump = str(Path(arguments.llvm_objdump).resolve(strict=True))
    environment = clean_environment()

    with tempfile.TemporaryDirectory(prefix="zom-module-init-native-") as temporary:
        root = Path(temporary)
        first = root / "first"
        second = root / "second"
        copy_package(DYNAMIC_PACKAGE, first, reverse=False)
        copy_package(DYNAMIC_PACKAGE, second, reverse=True)
        first_output = root / "objects-first"
        second_output = root / "objects-second"
        compile_objects(
            zomc,
            first / "Zom.toml",
            "module_init_native",
            first_output,
            environment=environment,
        )
        compile_objects(
            zomc,
            second / "Zom.toml",
            "module_init_native",
            second_output,
            environment=environment,
        )
        check_dynamic_objects(llvm_nm, llvm_objdump, first_output)
        check_dynamic_objects(llvm_nm, llvm_objdump, second_output)
        for name in ("module_init_native.o", "module_init_native.base.o"):
            expect(
                (first_output / name).read_bytes() == (second_output / name).read_bytes(),
                f"default object bytes depend on source discovery order: {name}",
            )
        base_defined = nm_symbols(llvm_nm, first_output / "module_init_native.base.o", True)
        base_init_symbols = [name for name in base_defined if name.startswith(INIT_PREFIX)]
        expect(len(base_init_symbols) == 1, f"base initializer symbols: {base_init_symbols}")
        const_output = root / "const-only.o"
        const_manifest = CONST_ONLY_PACKAGE / "Zom.toml"
        check_trace_and_fault_seams(
            zomc,
            llvm_nm,
            root,
            first / "Zom.toml",
            const_manifest,
            base_init_symbols[0],
            environment,
        )

        run_directory = root / "run"
        run_directory.mkdir()
        run_environment = dict(environment)
        run_environment["TMPDIR"] = str(run_directory)
        executed = run(
            [
                zomc,
                "run",
                "--manifest-path",
                str(first / "Zom.toml"),
                "--package",
                "module_init_native",
                "--bin",
                "module_init_native",
                "-O0",
            ],
            environment=run_environment,
        )
        expect(
            executed.returncode == 0,
            f"dynamic module program returned {executed.returncode}: {executed.stderr!r}",
        )
        expect(executed.stderr == b"", f"dynamic module program wrote stderr: {executed.stderr!r}")

        panic_directory = root / "panic-run"
        panic_directory.mkdir()
        panic_environment = dict(environment)
        panic_environment["TMPDIR"] = str(panic_directory)
        panic_environment["ZOM_TEST_INIT_FAULT_MODULE"] = "base"
        panic_environment["ZOM_TEST_INIT_FAULT_ACTION"] = "2"
        panicked = run(
            [
                zomc,
                "run",
                "--manifest-path",
                str(first / "Zom.toml"),
                "--package",
                "module_init_native",
                "--bin",
                "module_init_native",
                "-O0",
            ],
            environment=panic_environment,
        )
        expect(
            panicked.returncode == 101,
            f"fault-injected program returned {panicked.returncode}, expected 101",
        )
        expect(panicked.stdout == b"", f"panic program wrote stdout: {panicked.stdout!r}")
        lines = panicked.stderr.splitlines()
        expect(
            len(lines) == 1 and panicked.stderr.endswith(b"\n"),
            f"panic stderr is not one line: {panicked.stderr!r}",
        )
        expect(
            lines[0].startswith(b"zom: panic: explicit-panic: zom.module.init:1:1:"),
            f"panic stderr does not use RFC 0046 framing: {panicked.stderr!r}",
        )

        check_float_negation_runtime(zomc, root, environment)

        const_result = run(
            [
                zomc,
                "compile",
                "--manifest-path",
                str(const_manifest),
                "--package",
                "module_init_const_only",
                "--bin",
                "module_init_const_only",
                "--emit=binary",
                "-O0",
                "-o",
                str(const_output),
            ],
            environment=environment,
        )
        expect(
            const_result.returncode == 0,
            f"const-only package failed to compile: {const_result.stderr!r}",
        )
        expect(const_output.stat().st_size > 0, "const-only object is empty")
        const_defined = nm_symbols(llvm_nm, const_output, defined=True)
        expect(
            "zom.module_init" not in const_defined,
            "const-only object must not define a coordinator",
        )
        expect(
            not any(name.startswith(INIT_PREFIX) for name in const_defined),
            "const-only object must not define a module initializer",
        )
        for section in section_names(llvm_objdump, const_output):
            expect(
                not any(forbidden in section for forbidden in FORBIDDEN_SECTIONS),
                f"forbidden section {section} in const-only object",
            )

    print("module initialization native objects, runtime, panic, and compatibility verified")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
