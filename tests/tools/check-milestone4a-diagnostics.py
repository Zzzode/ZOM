#!/usr/bin/env python3
"""Exercise RFC 0070 Milestone 4a source diagnostics through the public zomc CLI.

Each package is written to a temporary workspace and compiled once with
`--emit=mir`. The check asserts the expected ZOM code, a non-zero exit, zero
internal incidents, and that a rejected package produces no MIR modules (the
pipeline stops before HIR/MIR/LIR). Independent packages run concurrently to
keep the ASan+UBSan CLI test comfortably bounded.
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
    zomc: str, manifest: Path, package: str, emit: str = "mir"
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


def require_success(zomc: str, manifest: Path, package: str) -> None:
    exit_code, output = compile_package(zomc, manifest, package, "mir")
    if exit_code != 0:
        raise RuntimeError(f"{package} unexpectedly failed:\n{output}")
    if "[ZOM" in output or "internal compiler error" in output:
        raise RuntimeError(f"{package} reported diagnostics:\n{output}")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--zomc", required=True)
    parser.add_argument("--jobs", type=int, default=None)
    arguments = parser.parse_args()
    if arguments.jobs is not None and arguments.jobs < 1:
        parser.error("--jobs must be at least 1")
    zomc = str(Path(arguments.zomc).resolve(strict=True))

    with tempfile.TemporaryDirectory(prefix="zom-m4a-diagnostics-") as temporary:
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

        def check_positive(name: str, source: str) -> None:
            manifest = write_package(root / name, name, {"main.zom": source})
            require_success(zomc, manifest, name)

        tasks = [
            lambda: check_package(
                "immutable_let_neg_copy",
                "import core::marker::{Copy};\n"
                "struct Cell { value: i32 }\n"
                "impl !Copy for Cell;\n"
                "let cell: Cell = Cell { value: 1 };\n",
                "ZOM4184",
            ),
            lambda: check_package(
                "immutable_let_linear",
                "import core::marker::{Linear};\n"
                "struct Token { value: i32 }\n"
                "unsafe impl Linear for Token;\n"
                "let token: Token = Token { value: 1 };\n",
                "ZOM4184",
            ),
            lambda: check_package(
                "immutable_let_deinit",
                "struct Managed { value: i32, deinit() {} }\n"
                "let managed: Managed = Managed { value: 1 };\n",
                "ZOM4184",
            ),
            lambda: check_package(
                "immutable_let_structural_drop",
                "import core::marker::{Linear};\n"
                "struct Token { value: i32 }\n"
                "unsafe impl Linear for Token;\n"
                "struct Holder { token: Token }\n"
                "let holder: Holder = Holder { token: Token { value: 1 } };\n",
                "ZOM4184",
            ),
            lambda: check_package(
                "const_neg_copy",
                "import core::marker::{Copy};\n"
                "struct Cell { value: i32 }\n"
                "impl !Copy for Cell;\n"
                "const cell: Cell = Cell { value: 1 };\n",
                "ZOM4184",
            ),
            lambda: check_package(
                "const_linear",
                "import core::marker::{Linear};\n"
                "struct Token { value: i32 }\n"
                "unsafe impl Linear for Token;\n"
                "const token: Token = Token { value: 1 };\n",
                "ZOM4184",
            ),
            lambda: check_package(
                "const_deinit",
                "struct Managed { value: i32, deinit() {} }\n"
                "const managed: Managed = Managed { value: 1 };\n",
                "ZOM4184",
            ),
            lambda: check_package(
                "const_structural_drop",
                "import core::marker::{Copy};\n"
                "struct Cell { value: i32 }\n"
                "impl !Copy for Cell;\n"
                "struct Holder { cell: Cell }\n"
                "const holder: Holder = Holder { cell: Cell { value: 1 } };\n",
                "ZOM4184",
            ),
            lambda: check_package(
                "task_sync_direct_read",
                "import core::marker::{Copy, Sync};\n"
                "import core::task::{Task};\n"
                "struct Cell { value: i32 }\n"
                "unsafe impl Copy for Cell;\n"
                "impl !Sync for Cell;\n"
                "let cell: Cell = Cell { value: 1 };\n"
                "fn compute(value: i64) -> i64 { return value + 1; }\n"
                "fn main() -> i32 {\n"
                "  let work = spawn compute(21);\n"
                "  let result = work.join();\n"
                "  let copy = cell;\n"
                "  return 0;\n"
                "}\n",
                "ZOM4151",
                forbidden_codes=("ZOM4184", "ZOM4186"),
            ),
            lambda: check_package(
                "task_sync_shared_borrow",
                "import core::marker::{Copy, Sync};\n"
                "import core::task::{Task};\n"
                "struct Cell { value: i32 }\n"
                "unsafe impl Copy for Cell;\n"
                "impl !Sync for Cell;\n"
                "let cell: Cell = Cell { value: 1 };\n"
                "fn compute(value: i64) -> i64 { return value + 1; }\n"
                "fn main() -> i32 {\n"
                "  let work = spawn compute(21);\n"
                "  let result = work.join();\n"
                "  let reference = &cell;\n"
                "  return 0;\n"
                "}\n",
                "ZOM4151",
                forbidden_codes=("ZOM4184", "ZOM4186"),
            ),
            lambda: check_package(
                "task_sync_scope_only",
                "import core::marker::{Copy, Sync};\n"
                "struct Cell { value: i32 }\n"
                "unsafe impl Copy for Cell;\n"
                "impl !Sync for Cell;\n"
                "let cell: Cell = Cell { value: 1 };\n"
                "fn main() -> i32 {\n"
                "  let scoped = scope { let x: i32 = 1; x };\n"
                "  let copy = cell;\n"
                "  return scoped;\n"
                "}\n",
                "ZOM4151",
                forbidden_codes=("ZOM4184", "ZOM4186"),
            ),
            lambda: check_package(
                "mutable_then_task",
                "import core::task::{Task};\n"
                "mut counter: i32 = 1;\n"
                "fn compute(value: i64) -> i64 { return value + 1; }\n"
                "fn main() -> i32 {\n"
                "  let work = spawn compute(21);\n"
                "  let result = work.join();\n"
                "  return 0;\n"
                "}\n",
                "ZOM4186",
                exact_count=1,
            ),
            lambda: check_package(
                "task_then_mutable",
                "import core::task::{Task};\n"
                "fn compute(value: i64) -> i64 { return value + 1; }\n"
                "fn main() -> i32 {\n"
                "  let work = spawn compute(21);\n"
                "  let result = work.join();\n"
                "  return 0;\n"
                "}\n"
                "mut counter: i32 = 1;\n",
                "ZOM4186",
                exact_count=1,
            ),
            lambda: check_package(
                "mutable_then_scope",
                "mut counter: i32 = 1;\n"
                "fn main() -> i32 {\n"
                "  let scoped = scope { let x: i32 = 1; x };\n"
                "  return scoped;\n"
                "}\n",
                "ZOM4186",
                exact_count=1,
            ),
            lambda: check_package(
                "exported_mut",
                "mut counter: i32 = 1;\nexport { counter };\n",
                "ZOM4186",
            ),
            lambda: check_package(
                "const_borrow_redline",
                "const C: i32 = 1;\nfn main() -> i32 { let r = &C; return 0; }\n",
                "ZOM4191",
            ),
            lambda: check_package(
                "immutable_assign_redline",
                "import core::marker::{Copy, Sync};\n"
                "struct Cell { value: i32 }\n"
                "unsafe impl Copy for Cell;\n"
                "impl !Sync for Cell;\n"
                "let cell: Cell = Cell { value: 1 };\n"
                "fn main() -> i32 {\n"
                "  let value = scope { let x: i32 = 1; x };\n"
                "  cell = Cell { value: 2 };\n"
                "  return value;\n"
                "}\n",
                "ZOM4024",
                forbidden_codes=("ZOM4151", "ZOM4184", "ZOM4186"),
            ),
            lambda: check_package(
                "immutable_mut_borrow_redline",
                "import core::marker::{Copy, Sync};\n"
                "import core::task::{Task};\n"
                "struct Cell { value: i32 }\n"
                "unsafe impl Copy for Cell;\n"
                "impl !Sync for Cell;\n"
                "let cell: Cell = Cell { value: 1 };\n"
                "fn compute(value: i64) -> i64 { return value + 1; }\n"
                "fn main() -> i32 {\n"
                "  let work = spawn compute(21);\n"
                "  let result = work.join();\n"
                "  let reference = &mut cell;\n"
                "  return 0;\n"
                "}\n",
                "ZOM4024",
                forbidden_codes=("ZOM4151",),
            ),
            lambda: check_package(
                "task_projection_mut_borrow_field",
                "import core::marker::{Copy, Sync};\n"
                "struct Cell { value: i32 }\n"
                "unsafe impl Copy for Cell;\n"
                "impl !Sync for Cell;\n"
                "let cell: Cell = Cell { value: 1 };\n"
                "fn main() -> i32 {\n"
                "  let value = scope { let x: i32 = 1; x };\n"
                "  let reference = &mut cell.value;\n"
                "  return value;\n"
                "}\n",
                "ZOM4024",
                forbidden_codes=("ZOM4151",),
            ),
            lambda: check_package(
                "task_projection_mut_borrow_index",
                "import core::marker::{Copy, Sync};\n"
                "struct Cell { value: i32 }\n"
                "unsafe impl Copy for Cell;\n"
                "impl !Sync for Cell;\n"
                "let arr: [Cell; 2] = [Cell { value: 1 }, Cell { value: 2 }];\n"
                "fn main() -> i32 {\n"
                "  let value = scope { let x: i32 = 1; x };\n"
                "  let reference = &mut arr[0];\n"
                "  return value;\n"
                "}\n",
                "ZOM4024",
                forbidden_codes=("ZOM4151",),
            ),
            lambda: check_package(
                "task_projection_mut_borrow_nested",
                "import core::marker::{Copy, Sync};\n"
                "struct Cell { value: i32 }\n"
                "unsafe impl Copy for Cell;\n"
                "impl !Sync for Cell;\n"
                "let arr: [Cell; 2] = [Cell { value: 1 }, Cell { value: 2 }];\n"
                "fn main() -> i32 {\n"
                "  let value = scope { let x: i32 = 1; x };\n"
                "  let reference = &mut arr[0].value;\n"
                "  return value;\n"
                "}\n",
                "ZOM4024",
                forbidden_codes=("ZOM4151",),
            ),
            lambda: check_package(
                "task_projection_field_assign",
                "import core::marker::{Copy, Sync};\n"
                "struct Cell { value: i32 }\n"
                "unsafe impl Copy for Cell;\n"
                "impl !Sync for Cell;\n"
                "let cell: Cell = Cell { value: 1 };\n"
                "fn main() -> i32 {\n"
                "  let value = scope { let x: i32 = 1; x };\n"
                "  cell.value = 2;\n"
                "  return value;\n"
                "}\n",
                "ZOM4099",
                forbidden_codes=("ZOM4151",),
            ),
            lambda: check_package(
                "task_projection_field_compound_assign",
                "import core::marker::{Copy, Sync};\n"
                "struct Cell { value: i32 }\n"
                "unsafe impl Copy for Cell;\n"
                "impl !Sync for Cell;\n"
                "let cell: Cell = Cell { value: 1 };\n"
                "fn main() -> i32 {\n"
                "  let value = scope { let x: i32 = 1; x };\n"
                "  cell.value += 1;\n"
                "  return value;\n"
                "}\n",
                "ZOM4099",
                forbidden_codes=("ZOM4151",),
            ),
            lambda: check_package(
                "task_projection_shared_borrow_field",
                "import core::marker::{Copy, Sync};\n"
                "struct Cell { value: i32 }\n"
                "unsafe impl Copy for Cell;\n"
                "impl !Sync for Cell;\n"
                "let cell: Cell = Cell { value: 1 };\n"
                "fn main() -> i32 {\n"
                "  let value = scope { let x: i32 = 1; x };\n"
                "  let reference = &cell.value;\n"
                "  return value;\n"
                "}\n",
                "ZOM4151",
                forbidden_codes=("ZOM4024", "ZOM4184", "ZOM4186"),
            ),
            lambda: check_package(
                "task_projection_shared_borrow_index",
                "import core::marker::{Copy, Sync};\n"
                "struct Cell { value: i32 }\n"
                "unsafe impl Copy for Cell;\n"
                "impl !Sync for Cell;\n"
                "let arr: [Cell; 2] = [Cell { value: 1 }, Cell { value: 2 }];\n"
                "fn main() -> i32 {\n"
                "  let value = scope { let x: i32 = 1; x };\n"
                "  let reference = &arr[0];\n"
                "  return value;\n"
                "}\n",
                "ZOM4151",
                forbidden_codes=("ZOM4024", "ZOM4184", "ZOM4186"),
            ),
            lambda: check_package(
                "task_projection_shared_borrow_nested",
                "import core::marker::{Copy, Sync};\n"
                "struct Cell { value: i32 }\n"
                "unsafe impl Copy for Cell;\n"
                "impl !Sync for Cell;\n"
                "let arr: [Cell; 2] = [Cell { value: 1 }, Cell { value: 2 }];\n"
                "fn main() -> i32 {\n"
                "  let value = scope { let x: i32 = 1; x };\n"
                "  let reference = &arr[0].value;\n"
                "  return value;\n"
                "}\n",
                "ZOM4151",
                forbidden_codes=("ZOM4024", "ZOM4184", "ZOM4186"),
            ),
            lambda: check_package(
                "task_projection_index_read_borrow",
                "import core::marker::{Copy, Sync};\n"
                "struct Cell { value: i32 }\n"
                "unsafe impl Copy for Cell;\n"
                "impl !Sync for Cell;\n"
                "let cell: Cell = Cell { value: 1 };\n"
                "fn main() -> i32 {\n"
                "  let value = scope { let x: i32 = 1; x };\n"
                "  mut local_arr: [i32; 2] = [0, 0];\n"
                "  let reference = &mut local_arr[cell.value];\n"
                "  return value;\n"
                "}\n",
                "ZOM4151",
                forbidden_codes=("ZOM4024", "ZOM4184", "ZOM4186"),
            ),
            lambda: check_package(
                "task_projection_index_read_assign",
                "import core::marker::{Copy, Sync};\n"
                "struct Cell { value: i32 }\n"
                "unsafe impl Copy for Cell;\n"
                "impl !Sync for Cell;\n"
                "let cell: Cell = Cell { value: 1 };\n"
                "fn main() -> i32 {\n"
                "  let value = scope { let x: i32 = 1; x };\n"
                "  mut local_arr: [i32; 2] = [0, 0];\n"
                "  local_arr[cell.value] = 1;\n"
                "  return value;\n"
                "}\n",
                "ZOM4151",
                forbidden_codes=("ZOM4024", "ZOM4184", "ZOM4186"),
            ),
            lambda: check_package(
                "const_projection_borrow_redline",
                "import core::marker::{Copy, Sync};\n"
                "struct Pair { value: i32 }\n"
                "unsafe impl Copy for Pair;\n"
                "impl !Sync for Pair;\n"
                "const pair: Pair = Pair { value: 1 };\n"
                "fn main() -> i32 {\n"
                "  let value = scope { let x: i32 = 1; x };\n"
                "  let reference = &pair.value;\n"
                "  return value;\n"
                "}\n",
                "ZOM4191",
                forbidden_codes=("ZOM4151",),
            ),
            lambda: check_positive(
                "copy_immutable_storage",
                "import core::marker::{Copy};\n"
                "struct Pair { a: i32, b: bool }\n"
                "const pair: Pair = Pair { a: 1, b: true };\n"
                "let values: [Pair; 2] = [Pair { a: 2, b: false }, Pair { a: 3, b: true }];\n"
                "fn main() -> i32 { return pair.a; }\n",
            ),
            lambda: check_positive(
                "non_task_non_sync",
                "import core::marker::{Copy, Sync};\n"
                "struct Cell { value: i32 }\n"
                "unsafe impl Copy for Cell;\n"
                "impl !Sync for Cell;\n"
                "let cell: Cell = Cell { value: 1 };\n"
                "fn main() -> i32 {\n"
                "  let copy = cell;\n"
                "  return copy.value;\n"
                "}\n",
            ),
            lambda: check_package(
                "task_update_field_postfix_inc",
                "import core::marker::{Copy, Sync};\n"
                "struct Cell { value: i32 }\n"
                "unsafe impl Copy for Cell;\n"
                "impl !Sync for Cell;\n"
                "let cell: Cell = Cell { value: 1 };\n"
                "fn main() -> i32 {\n"
                "  let value = scope { let x: i32 = 1; x };\n"
                "  cell.value++;\n"
                "  return value;\n"
                "}\n",
                "ZOM4099",
                forbidden_codes=("ZOM4151",),
            ),
            lambda: check_package(
                "task_update_field_postfix_dec",
                "import core::marker::{Copy, Sync};\n"
                "struct Cell { value: i32 }\n"
                "unsafe impl Copy for Cell;\n"
                "impl !Sync for Cell;\n"
                "let cell: Cell = Cell { value: 1 };\n"
                "fn main() -> i32 {\n"
                "  let value = scope { let x: i32 = 1; x };\n"
                "  cell.value--;\n"
                "  return value;\n"
                "}\n",
                "ZOM4099",
                forbidden_codes=("ZOM4151",),
            ),
            lambda: check_package(
                "task_update_field_prefix_inc",
                "import core::marker::{Copy, Sync};\n"
                "struct Cell { value: i32 }\n"
                "unsafe impl Copy for Cell;\n"
                "impl !Sync for Cell;\n"
                "let cell: Cell = Cell { value: 1 };\n"
                "fn main() -> i32 {\n"
                "  let value = scope { let x: i32 = 1; x };\n"
                "  ++cell.value;\n"
                "  return value;\n"
                "}\n",
                "ZOM4099",
                forbidden_codes=("ZOM4151",),
            ),
            lambda: check_package(
                "task_update_field_prefix_dec",
                "import core::marker::{Copy, Sync};\n"
                "struct Cell { value: i32 }\n"
                "unsafe impl Copy for Cell;\n"
                "impl !Sync for Cell;\n"
                "let cell: Cell = Cell { value: 1 };\n"
                "fn main() -> i32 {\n"
                "  let value = scope { let x: i32 = 1; x };\n"
                "  --cell.value;\n"
                "  return value;\n"
                "}\n",
                "ZOM4099",
                forbidden_codes=("ZOM4151",),
            ),
            lambda: check_package(
                "task_update_indexed_field_postfix_inc",
                "import core::marker::{Copy, Sync};\n"
                "struct Cell { value: i32 }\n"
                "unsafe impl Copy for Cell;\n"
                "impl !Sync for Cell;\n"
                "let arr: [Cell; 2] = [Cell { value: 1 }, Cell { value: 2 }];\n"
                "fn main() -> i32 {\n"
                "  let value = scope { let x: i32 = 1; x };\n"
                "  arr[0].value++;\n"
                "  return value;\n"
                "}\n",
                "ZOM4099",
                forbidden_codes=("ZOM4151",),
            ),
            lambda: check_package(
                "task_update_indexed_field_prefix_dec",
                "import core::marker::{Copy, Sync};\n"
                "struct Cell { value: i32 }\n"
                "unsafe impl Copy for Cell;\n"
                "impl !Sync for Cell;\n"
                "let arr: [Cell; 2] = [Cell { value: 1 }, Cell { value: 2 }];\n"
                "fn main() -> i32 {\n"
                "  let value = scope { let x: i32 = 1; x };\n"
                "  --arr[0].value;\n"
                "  return value;\n"
                "}\n",
                "ZOM4099",
                forbidden_codes=("ZOM4151",),
            ),
            lambda: check_package(
                "task_update_direct_postfix_inc",
                "import core::marker::{Copy, Sync};\n"
                "struct Cell { value: i32 }\n"
                "unsafe impl Copy for Cell;\n"
                "impl !Sync for Cell;\n"
                "let cell: Cell = Cell { value: 1 };\n"
                "fn main() -> i32 {\n"
                "  let value = scope { let x: i32 = 1; x };\n"
                "  cell++;\n"
                "  return value;\n"
                "}\n",
                "ZOM4099",
                forbidden_codes=("ZOM4151",),
            ),
            lambda: check_package(
                "task_update_direct_prefix_inc",
                "import core::marker::{Copy, Sync};\n"
                "struct Cell { value: i32 }\n"
                "unsafe impl Copy for Cell;\n"
                "impl !Sync for Cell;\n"
                "let cell: Cell = Cell { value: 1 };\n"
                "fn main() -> i32 {\n"
                "  let value = scope { let x: i32 = 1; x };\n"
                "  ++cell;\n"
                "  return value;\n"
                "}\n",
                "ZOM4099",
                forbidden_codes=("ZOM4151",),
            ),
            lambda: check_package(
                "task_update_index_read_postfix_inc",
                "import core::marker::{Copy, Sync};\n"
                "struct Cell { value: i32 }\n"
                "unsafe impl Copy for Cell;\n"
                "impl !Sync for Cell;\n"
                "let cell: Cell = Cell { value: 1 };\n"
                "fn main() -> i32 {\n"
                "  let value = scope { let x: i32 = 1; x };\n"
                "  mut local_arr: [i32; 2] = [0, 0];\n"
                "  local_arr[cell.value]++;\n"
                "  return value;\n"
                "}\n",
                "ZOM4151",
                forbidden_codes=("ZOM4024", "ZOM4099", "ZOM4184", "ZOM4186"),
                exact_count=1,
            ),
            lambda: check_package(
                "task_update_index_read_prefix_inc",
                "import core::marker::{Copy, Sync};\n"
                "struct Cell { value: i32 }\n"
                "unsafe impl Copy for Cell;\n"
                "impl !Sync for Cell;\n"
                "let cell: Cell = Cell { value: 1 };\n"
                "fn main() -> i32 {\n"
                "  let value = scope { let x: i32 = 1; x };\n"
                "  mut local_arr: [i32; 2] = [0, 0];\n"
                "  ++local_arr[cell.value];\n"
                "  return value;\n"
                "}\n",
                "ZOM4151",
                forbidden_codes=("ZOM4024", "ZOM4099", "ZOM4184", "ZOM4186"),
                exact_count=1,
            ),
            lambda: check_package(
                "task_update_index_read_with_update_base",
                "import core::marker::{Copy, Sync};\n"
                "struct Cell { value: i32 }\n"
                "unsafe impl Copy for Cell;\n"
                "impl !Sync for Cell;\n"
                "let arr: [Cell; 2] = [Cell { value: 1 }, Cell { value: 2 }];\n"
                "let other: Cell = Cell { value: 3 };\n"
                "fn main() -> i32 {\n"
                "  let value = scope { let x: i32 = 1; x };\n"
                "  arr[other.value].value++;\n"
                "  return value;\n"
                "}\n",
                "ZOM4151",
                forbidden_codes=("ZOM4024", "ZOM4184", "ZOM4186"),
                exact_count=1,
            ),
        ]
        available = max(1, os.cpu_count() or 1)
        requested = 4 if arguments.jobs is None else arguments.jobs
        workers = min(requested, available)
        with ThreadPoolExecutor(max_workers=workers) as executor:
            futures = [executor.submit(task) for task in tasks]
            for future in futures:
                future.result()

    print("Milestone 4a safety and capability gates reject before MIR with zero incidents")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
