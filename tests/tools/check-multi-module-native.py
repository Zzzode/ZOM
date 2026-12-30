#!/usr/bin/env python3
"""Verify multi-module native object emission, linking, and execution.

The driver compiles a diamond-shaped package (base, left, right, root) with an
imported immutable let, a const substitution, read-only global reads, and
address-taking of imported globals. It checks:

- one object per module with canonical module-derived names,
- read-only `zom.global.<digest>` definitions and undefined cross-object uses,
- a unique external `zom.module_init` in the root object only,
- no dependency external function symbol collisions,
- no init-array or constructor sections in any object,
- byte-identical object output for opposite source creation orders,
- native execution return status.

The driver exercises only the public `zomc` process and object artifacts; it
does not assert compiler source text.
"""

from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import tempfile
from pathlib import Path

PACKAGE = Path(__file__).resolve().parent.parent / "integration" / "multi-module-native"
EXPECTED_STATUS = 80
EXPECTED_OBJECTS = {
    "multi_module_native.o",
    "multi_module_native.base.o",
    "multi_module_native.left.o",
    "multi_module_native.right.o",
}
FORBIDDEN_SECTIONS = (
    ".init_array",
    "__mod_init_func",
    ".ctors",
    "__TEXT,__mod_init_func",
)
FORBIDDEN_SYMBOLS = ("llvm.global_ctors",)


def run(command: list[str], cwd: Path | None = None) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        command,
        cwd=str(cwd) if cwd is not None else None,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        check=False,
    )


def compile_package(
    zomc: str, manifest: Path, output: Path, emit: str, optimization: str = "0"
) -> None:
    result = run(
        [
            zomc,
            "compile",
            "--manifest-path",
            str(manifest),
            "--package",
            "multi_module_native",
            "--bin",
            "multi_module_native",
            f"--emit={emit}",
            f"-O{optimization}",
            "-o",
            str(output),
        ]
    )
    if result.returncode != 0:
        raise RuntimeError(f"multi-module {emit} emission failed:\n{result.stdout}")


def nm_symbols(llvm_nm: str, object_path: Path, defined: bool) -> dict[str, str]:
    flag = "--defined-only" if defined else "--undefined-only"
    result = run([llvm_nm, flag, str(object_path)])
    if result.returncode != 0:
        raise RuntimeError(f"llvm-nm failed for {object_path}:\n{result.stdout}")
    symbols: dict[str, str] = {}
    for line in result.stdout.splitlines():
        fields = line.split()
        if len(fields) < 2:
            continue
        symbol_type, name = fields[-2], fields[-1]
        symbols[name] = symbol_type
    return symbols


def section_names(llvm_objdump: str, object_path: Path) -> list[str]:
    result = run([llvm_objdump, "-h", str(object_path)])
    if result.returncode != 0:
        raise RuntimeError(f"llvm-objdump failed for {object_path}:\n{result.stdout}")
    names: list[str] = []
    for line in result.stdout.splitlines():
        fields = line.split()
        if len(fields) >= 2 and fields[0].isdigit():
            names.append(fields[1])
    return names


def check_object_set(
    llvm_nm: str, llvm_objdump: str, output_dir: Path, expected: set[str]
) -> tuple[dict[str, dict[str, str]], dict[str, dict[str, str]]]:
    actual = {path.name for path in output_dir.glob("*.o")}
    if actual != expected:
        raise RuntimeError(f"unexpected module objects: {sorted(actual)} != {sorted(expected)}")
    defined_by_object: dict[str, dict[str, str]] = {}
    undefined_by_object: dict[str, dict[str, str]] = {}
    all_defined_globals: dict[str, str] = {}
    for name in sorted(expected):
        path = output_dir / name
        if path.stat().st_size == 0:
            raise RuntimeError(f"module object is empty: {name}")
        sections = section_names(llvm_objdump, path)
        for section in sections:
            if any(forbidden in section for forbidden in FORBIDDEN_SECTIONS):
                raise RuntimeError(f"forbidden initialization section {section} in {name}")
        defined = nm_symbols(llvm_nm, path, defined=True)
        undefined = nm_symbols(llvm_nm, path, defined=False)
        defined_by_object[name] = defined
        undefined_by_object[name] = undefined
        for symbol in FORBIDDEN_SYMBOLS:
            if symbol in defined or symbol in undefined:
                raise RuntimeError(f"forbidden symbol {symbol} in {name}")
        is_root = name == "multi_module_native.o"
        module_init = "zom.module_init" in defined
        if is_root and not module_init:
            raise RuntimeError("root module object does not define zom.module_init")
        if not is_root and (module_init or "zom.module_init" in undefined):
            raise RuntimeError(f"dependency module object references zom.module_init: {name}")
        if is_root and defined.get("zom.module_init") not in ("T", "W"):
            raise RuntimeError(
                f"root zom.module_init is not an external definition: {defined.get('zom.module_init')}"
            )
        for symbol, symbol_type in defined.items():
            if symbol.startswith("zom.global."):
                if symbol_type not in ("R", "r"):
                    raise RuntimeError(
                        f"zom.global symbol is not read-only data in {name}: {symbol} {symbol_type}"
                    )
                if symbol_type == "R":
                    if symbol in all_defined_globals:
                        raise RuntimeError(
                            f"duplicate external zom.global definition: {symbol}"
                        )
                    all_defined_globals[symbol] = name
        if not is_root:
            for symbol, symbol_type in defined.items():
                if symbol_type.isupper() and symbol.startswith("zom.function."):
                    raise RuntimeError(
                        f"dependency function is externally visible in {name}: {symbol}"
                    )
    if len(all_defined_globals) != 4:
        raise RuntimeError(
            f"expected four external read-only module globals, got {len(all_defined_globals)}: "
            f"{sorted(all_defined_globals)}"
        )
    for symbol, defining_object in all_defined_globals.items():
        used = [
            name
            for name, undefined in undefined_by_object.items()
            if symbol in undefined
        ]
        if not used:
            raise RuntimeError(f"module global {symbol} ({defining_object}) has no cross-object use")
    root_defined = defined_by_object["multi_module_native.o"]
    if any(symbol.startswith("zom.global.") for symbol in root_defined):
        raise RuntimeError("root module unexpectedly defines a module global")
    return defined_by_object, undefined_by_object


def write_cross_crate_workspace(root: Path, dependency: str) -> Path:
    workspace = root / f"cross-crate-{dependency}"
    workspace.mkdir(parents=True)
    (workspace / "Zom.toml").write_text(
        f'[workspace]\nmembers = ["app", "{dependency}"]\n', encoding="utf-8"
    )
    provider = workspace / dependency
    (provider / "src").mkdir(parents=True)
    (provider / "Zom.toml").write_text(
        f'[package]\nname = "{dependency}"\nversion = "1.0.0"\nedition = "2026"\n\n'
        '[lib]\npath = "src/lib.zom"\n',
        encoding="utf-8",
    )
    (provider / "src" / "lib.zom").write_text(
        "let answer: i32 = 7;\nexport { answer };\n", encoding="utf-8"
    )
    application = workspace / "app"
    (application / "src").mkdir(parents=True)
    (application / "Zom.toml").write_text(
        '[package]\nname = "app"\nversion = "1.0.0"\nedition = "2026"\n\n'
        '[[bin]]\nname = "app"\npath = "src/main.zom"\n\n'
        f'[dependencies]\n{dependency} = {{ path = "../{dependency}", version = "^1.0.0" }}\n',
        encoding="utf-8",
    )
    (application / "src" / "main.zom").write_text(
        f"import {dependency}::{{answer}};\nfn main() -> i32 {{ return answer; }}\n",
        encoding="utf-8",
    )
    return workspace / "Zom.toml"


def compile_cross_crate(
    zomc: str, manifest: Path, dependency: str, output: Path, optimization: str
) -> None:
    result = run(
        [
            zomc,
            "compile",
            "--manifest-path",
            str(manifest),
            "--package",
            "app",
            "--bin",
            "app",
            "--emit=binary",
            f"-O{optimization}",
            "--update-lock",
            "-o",
            str(output),
        ]
    )
    if result.returncode != 0:
        raise RuntimeError(
            f"cross-crate {dependency} binary emission at -O{optimization} failed:\n{result.stdout}"
        )


def run_cross_crate(
    zomc: str, manifest: Path, package: str, target: str, optimization: str, cwd: Path
) -> int:
    run_directory = cwd / f"run-profile-{optimization}"
    run_directory.mkdir(parents=True, exist_ok=True)
    environment = dict(os.environ)
    environment["TMPDIR"] = str(run_directory)
    executed = subprocess.run(
        [
            zomc,
            "run",
            "--manifest-path",
            str(manifest),
            "--package",
            package,
            "--bin",
            target,
            f"-O{optimization}",
        ],
        cwd=str(cwd),
        env=environment,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        check=False,
    )
    if executed.returncode != 7:
        raise RuntimeError(
            f"cross-crate program at -O{optimization} returned {executed.returncode}, expected 7\n"
            f"{executed.stdout}{executed.stderr}"
        )
    return executed.returncode


def write_ambiguous_package(root: Path) -> Path:
    package = root / "ambiguous"
    (package / "src").mkdir(parents=True)
    (package / "Zom.toml").write_text(
        '[package]\nname = "ambiguous"\nversion = "1.0.0"\nedition = "2026"\n\n'
        '[lib]\npath = "src/lib.zom"\n\n'
        '[[bin]]\nname = "ambiguous"\npath = "src/main.zom"\n',
        encoding="utf-8",
    )
    (package / "src" / "lib.zom").write_text(
        "module ambiguous;\nfn library_value() -> i32 { return 1; }\nexport { library_value };\n",
        encoding="utf-8",
    )
    (package / "src" / "main.zom").write_text(
        "module ambiguous;\nfn main() -> i32 { return 2; }\n", encoding="utf-8"
    )
    return package / "Zom.toml"


def write_package(source_dir: Path, destination: Path, reverse_files: bool) -> None:
    destination.mkdir(parents=True)
    (destination / "src").mkdir()
    shutil.copy2(source_dir / "Zom.toml", destination / "Zom.toml")
    files = sorted((source_dir / "src").glob("*.zom"))
    if reverse_files:
        files.reverse()
    for path in files:
        shutil.copy2(path, destination / "src" / path.name)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--zomc", required=True)
    parser.add_argument("--llvm-nm", required=True)
    parser.add_argument("--llvm-objdump", required=True)
    arguments = parser.parse_args()
    zomc = str(Path(arguments.zomc).resolve(strict=True))
    llvm_nm = str(Path(arguments.llvm_nm).resolve(strict=True))
    llvm_objdump = str(Path(arguments.llvm_objdump).resolve(strict=True))

    with tempfile.TemporaryDirectory(prefix="zom-multi-module-native-") as temporary:
        root = Path(temporary)
        order_a = root / "a"
        order_b = root / "b"
        write_package(PACKAGE, order_a, reverse_files=False)
        write_package(PACKAGE, order_b, reverse_files=True)

        output_a = root / "objects-a"
        output_b = root / "objects-b"
        output_a.mkdir()
        output_b.mkdir()
        compile_package(zomc, order_a / "Zom.toml", output_a, "binary")
        compile_package(zomc, order_b / "Zom.toml", output_b, "binary")
        check_object_set(llvm_nm, llvm_objdump, output_a, EXPECTED_OBJECTS)
        check_object_set(llvm_nm, llvm_objdump, output_b, EXPECTED_OBJECTS)
        for name in sorted(EXPECTED_OBJECTS):
            first = (output_a / name).read_bytes()
            second = (output_b / name).read_bytes()
            if first != second:
                raise RuntimeError(f"object bytes depend on source discovery order: {name}")

        ir_a = root / "ir-a"
        ir_b = root / "ir-b"
        ir_a.mkdir()
        ir_b.mkdir()
        compile_package(zomc, order_a / "Zom.toml", ir_a, "llvm-ir")
        compile_package(zomc, order_b / "Zom.toml", ir_b, "llvm-ir")
        expected_ir = {name[:-2] + ".ll" for name in EXPECTED_OBJECTS}
        actual_ir = {path.name for path in ir_a.glob("*.ll")}
        if actual_ir != expected_ir:
            raise RuntimeError(f"unexpected LLVM IR modules: {sorted(actual_ir)}")
        for name in sorted(expected_ir):
            if (ir_a / name).read_bytes() != (ir_b / name).read_bytes():
                raise RuntimeError(f"LLVM IR bytes depend on source discovery order: {name}")

        run_directory = root / "run"
        run_directory.mkdir()
        environment = dict(os.environ)
        environment["TMPDIR"] = str(run_directory)
        if "LLVM_PROFILE_FILE" in os.environ:
            environment["LLVM_PROFILE_FILE"] = os.environ["LLVM_PROFILE_FILE"]
        executed = subprocess.run(
            [
                zomc,
                "run",
                "--manifest-path",
                str(order_a / "Zom.toml"),
                "--package",
                "multi_module_native",
                "--bin",
                "multi_module_native",
            ],
            cwd=str(root),
            env=environment,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            check=False,
        )
        if executed.returncode != EXPECTED_STATUS:
            raise RuntimeError(
                f"multi-module program returned {executed.returncode}, expected "
                f"{EXPECTED_STATUS}\n{executed.stdout}{executed.stderr}"
            )

        for dependency in ("aaa", "zzz"):
            manifest = write_cross_crate_workspace(root, dependency)
            expected_objects = {f"{dependency}.o", "app.o"}
            for optimization in ("0", "2"):
                output = root / f"{dependency}-objects-O{optimization}"
                output.mkdir()
                compile_cross_crate(zomc, manifest, dependency, output, optimization)
                actual_objects = {path.name for path in output.glob("*.o")}
                if actual_objects != expected_objects:
                    raise RuntimeError(
                        f"cross-crate {dependency} objects at -O{optimization}: "
                        f"{sorted(actual_objects)} != {sorted(expected_objects)}"
                    )
                provider_defined = nm_symbols(llvm_nm, output / f"{dependency}.o", True)
                application_undefined = nm_symbols(llvm_nm, output / "app.o", False)
                provider_globals = {
                    name for name in provider_defined if name.startswith("zom.global.")
                }
                if len(provider_globals) != 1:
                    raise RuntimeError(
                        f"cross-crate {dependency} provider defines unexpected globals: "
                        f"{sorted(provider_globals)}"
                    )
                if not any(name in application_undefined for name in provider_globals):
                    raise RuntimeError(
                        f"cross-crate {dependency} application does not reference provider global"
                    )
                run_cross_crate(zomc, manifest, "app", "app", optimization, root)

        ambiguous_manifest = write_ambiguous_package(root)
        ambiguous_output = root / "ambiguous-output"
        ambiguous_output.mkdir()
        ambiguous_result = run(
            [
                zomc,
                "compile",
                "--manifest-path",
                str(ambiguous_manifest),
                "--package",
                "ambiguous",
                "--lib",
                "--bin",
                "ambiguous",
                "--emit=binary",
                "-O0",
                "-o",
                str(ambiguous_output),
            ]
        )
        if ambiguous_result.returncode == 0:
            raise RuntimeError("ambiguous multi-root package unexpectedly emitted objects")
        if "unique canonical crate root module" not in ambiguous_result.stdout:
            raise RuntimeError(
                f"ambiguous multi-root package failed for an unexpected reason:\n{ambiguous_result.stdout}"
            )
        if list(ambiguous_output.glob("*.o")):
            raise RuntimeError("ambiguous multi-root package wrote partial objects")

    print("multi-module native emission, symbol layout, and execution verified")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
