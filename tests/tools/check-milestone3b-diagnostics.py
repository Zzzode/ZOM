#!/usr/bin/env python3
"""Exercise RFC 0070 Milestone 3b source diagnostics through the public zomc CLI.

Each package is written to a temporary workspace and compiled with `--emit=mir`.
The check asserts the expected ZOM code, a non-zero exit, zero internal
incidents, and that a rejected package produces no MIR modules (the pipeline
stops before HIR/MIR/LIR). Independent packages run concurrently to keep the
ASan+UBSan CLI test comfortably bounded.
"""

from __future__ import annotations

import argparse
import os
import subprocess
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path


def write_package(root: Path, name: str, files: dict[str, str]) -> Path:
    source = root / "src"
    source.mkdir(parents=True)
    for filename, text in files.items():
        (source / filename).write_text(text, encoding="utf-8")
    (root / "Zom.toml").write_text(
        f'[package]\nname = "{name}"\nversion = "1.0.0"\nedition = "2026"\n\n'
        f'[[bin]]\nname = "{name}"\npath = "src/main.zom"\n',
        encoding="utf-8",
    )
    return root / "Zom.toml"


def compile_package(
    zomc: str,
    manifest: Path,
    package: str,
    emit: str = "mir",
    environment: dict[str, str] | None = None,
) -> tuple[int, str]:
    mode = "--check" if emit == "check" else f"--emit={emit}"
    command = [
        zomc,
        "compile",
        "--manifest-path",
        str(manifest),
        "--package",
        package,
        "--bin",
        package,
        mode,
    ]
    result = subprocess.run(
        command,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        env=environment,
        check=False,
    )
    return result.returncode, result.stdout


def require_diagnostic(
    zomc: str,
    manifest: Path,
    package: str,
    code: str,
    forbidden_codes: tuple[str, ...] = (),
    exact_count: int | None = None,
) -> None:
    exit_code, output = compile_package(zomc, manifest, package, "mir")
    if exit_code == 0:
        raise RuntimeError(f"{package} unexpectedly compiled:\n{output}")
    if "internal compiler error" in output or "InvariantViolation" in output:
        raise RuntimeError(f"{package} produced an internal incident:\n{output}")
    if f"[{code}]" not in output:
        raise RuntimeError(f"{package} did not report {code}:\n{output}")
    for forbidden in forbidden_codes:
        if f"[{forbidden}]" in output:
            raise RuntimeError(f"{package} unexpectedly reported {forbidden}:\n{output}")
    if exact_count is not None and output.count(f"[{code}]") != exact_count:
        raise RuntimeError(
            f"{package} reported {output.count(f'[{code}]')} {code} records, expected "
            f"{exact_count}:\n{output}"
        )
    if "=== module" in output:
        raise RuntimeError(f"{package} emitted MIR after {code}:\n{output}")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--zomc", required=True)
    arguments = parser.parse_args()
    zomc = str(Path(arguments.zomc).resolve(strict=True))

    with tempfile.TemporaryDirectory(prefix="zom-m3b-diagnostics-") as temporary:
        root = Path(temporary)

        def check_package(
            name: str,
            source: str,
            code: str,
            forbidden_codes: tuple[str, ...] = (),
            exact_count: int | None = None,
        ) -> None:
            manifest = write_package(root / name, name, {"main.zom": source})
            require_diagnostic(
                zomc,
                manifest,
                name,
                code,
                forbidden_codes=forbidden_codes,
                exact_count=exact_count,
            )

        def check_valid_multihop_chains() -> None:
            name = "valid_multihop_chains"
            manifest = write_package(
                root / name,
                name,
                {
                    "main.zom": (
                        "mut seed: i32 = 5;\n"
                        "mut rem: i32 = seed % 3;\n"
                        "mut quotient: i32 = seed / (seed + 1);\n"
                        "mut shift_seed: i32 = 1;\n"
                        "mut count: i32 = 5;\n"
                        "mut shifted: i32 = shift_seed << count;\n"
                        "mut wide_seed: u32 = 1;\n"
                        "mut wide_shifted: u32 = wide_seed << 31;\n"
                        "fn main() -> i32 { return rem + quotient + shifted; }\n"
                    ),
                },
            )
            exit_code, output = compile_package(zomc, manifest, name, "mir")
            if exit_code != 0:
                raise RuntimeError(f"{name} unexpectedly failed:\n{output}")
            if "[ZOM" in output or "internal compiler error" in output:
                raise RuntimeError(f"{name} reported diagnostics:\n{output}")
            if "globals 8 ===" not in output:
                raise RuntimeError(f"{name} did not emit all mutable globals:\n{output}")

        tasks = [
            lambda: check_package(
                "storage",
                "struct Box<T> { value: T }\n"
                "mut boxed: Box<i32> = Box { value: 1 };\n",
                "ZOM4184",
            ),
            lambda: check_package(
                "storage_negated_copy",
                "import core::marker::{Copy};\n"
                "struct Cell { value: i32 }\n"
                "impl !Copy for Cell;\n"
                "mut cell: Cell = Cell { value: 1 };\n",
                "ZOM4184",
            ),
            lambda: check_package(
                "storage_explicit_linear",
                "import core::marker::{Linear};\n"
                "struct Cell { value: i32 }\n"
                "unsafe impl Linear for Cell;\n"
                "mut cell: Cell = Cell { value: 1 };\n",
                "ZOM4184",
            ),
            lambda: check_package(
                "storage_nested_non_copy",
                "import core::marker::{Copy};\n"
                "struct Cell { value: i32 }\n"
                "struct Holder { cell: Cell }\n"
                "impl !Copy for Cell;\n"
                "mut seed: i32 = 1;\n"
                "mut holder: Holder = Holder { cell: Cell { value: seed } };\n",
                "ZOM4184",
            ),
            lambda: check_package(
                "storage_array_linear",
                "import core::marker::{Linear};\n"
                "struct Cell { value: i32 }\n"
                "unsafe impl Linear for Cell;\n"
                "mut cells: [Cell; 2] = [Cell { value: 1 }, Cell { value: 2 }];\n",
                "ZOM4184",
            ),
            lambda: check_package(
                "storage_destructor",
                "struct Managed { value: i32, deinit() {} }\n"
                "mut managed: Managed = Managed { value: 1 };\n",
                "ZOM4184",
            ),
            lambda: check_package(
                "arithmetic_divide_by_zero",
                "mut seed: i32 = 1;\nmut bad: i32 = seed / 0;\n",
                "ZOM4081",
            ),
            lambda: check_package(
                "arithmetic_remainder_by_zero",
                "mut seed: i32 = 1;\nmut bad: i32 = seed % 0;\n",
                "ZOM4081",
            ),
            lambda: check_package(
                "arithmetic_shift_out_of_range",
                "mut seed: i32 = 1;\nmut bad: i32 = seed << 64;\n",
                "ZOM4081",
            ),
            lambda: check_package(
                "arithmetic_mirror_divide_by_zero",
                "mut seed: i32 = 1;\nmut zero: i32 = 0;\nmut bad: i32 = seed / zero;\n",
                "ZOM4081",
            ),
            lambda: check_package(
                "arithmetic_mirror_expression_divide_by_zero",
                "mut seed: i32 = 1;\nmut zero: i32 = 0;\n"
                "mut bad: i32 = seed / (zero + 0);\n",
                "ZOM4081",
            ),
            lambda: check_package(
                "arithmetic_mirror_shift_out_of_range",
                "mut seed: i32 = 1;\nmut count: i32 = 64;\n"
                "mut bad: i32 = seed << count;\n",
                "ZOM4081",
            ),
            lambda: check_package(
                "arithmetic_mirror_negative_shift",
                "mut seed: i32 = 1;\nmut count: i32 = -1;\n"
                "mut bad: i32 = seed >> count;\n",
                "ZOM4081",
            ),
            lambda: check_package(
                "exported_mut",
                "mut counter: i32 = 1;\nexport { counter };\n",
                "ZOM4186",
            ),            lambda: check_package(
                "arithmetic_derived_zero_divide",
                "mut seed: i32 = 1;\nmut z: i32 = seed - 1;\n"
                "mut bad: i32 = seed / z;\n",
                "ZOM4081",
            ),
            lambda: check_package(
                "arithmetic_derived_zero_remainder",
                "mut seed: i32 = 1;\nmut z: i32 = seed - 1;\n"
                "mut bad: i32 = seed % z;\n",
                "ZOM4081",
            ),
            lambda: check_package(
                "arithmetic_derived_shift_out_of_range",
                "mut seed: i32 = 1;\nmut count: i32 = seed + 31;\n"
                "mut bad: i32 = seed << count;\n",
                "ZOM4081",
            ),
            lambda: check_package(
                "arithmetic_derived_negative_shift",
                "mut seed: i32 = 1;\nmut count: i32 = -seed;\n"
                "mut bad: i32 = seed >> count;\n",
                "ZOM4081",
            ),
            lambda: check_package(
                "arithmetic_multihop_zero_divide",
                "mut seed: i32 = 1;\nmut z: i32 = seed - 1;\n"
                "mut z2: i32 = z + 0;\nmut bad: i32 = seed / z2;\n",
                "ZOM4081",
            ),
            lambda: check_package(
                "arithmetic_bitwise_chain_zero_divide",
                "mut seed: i32 = 1;\nmut z: i32 = ~(seed - 1) + 1;\n"
                "mut bad: i32 = seed / z;\n",
                "ZOM4081",
            ),
            lambda: check_package(
                "arithmetic_signed_min_divide",
                "mut minv: i32 = -2147483647 - 1;\nmut one: i32 = 1;\n"
                "mut neg: i32 = -one;\nmut bad: i32 = minv / neg;\n",
                "ZOM4081",
            ),
            lambda: check_package(
                "arithmetic_signed_min_remainder",
                "mut minv: i32 = -2147483647 - 1;\nmut one: i32 = 1;\n"
                "mut neg: i32 = -one;\nmut bad: i32 = minv % neg;\n",
                "ZOM4081",
            ),
            check_valid_multihop_chains,
        ]
        workers = min(4, max(1, os.cpu_count() or 1))
        with ThreadPoolExecutor(max_workers=workers) as executor:
            futures = [executor.submit(task) for task in tasks]
            for future in futures:
                future.result()

    print("Milestone 3b diagnostics reject before MIR with zero incidents")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
