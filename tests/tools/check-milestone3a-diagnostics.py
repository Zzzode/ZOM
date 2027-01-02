#!/usr/bin/env python3
"""Exercise RFC 0070 Milestone 3a source diagnostics through the public zomc CLI.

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
    update_lock: bool = False,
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
    if update_lock:
        command.append("--update-lock")
    result = subprocess.run(
        command,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        check=False,
    )
    return result.returncode, result.stdout


def write_dependency_workspace(root: Path, dependency: str, mutable: bool) -> Path:
    workspace = root / f"cross_crate_{dependency}"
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
    if mutable:
        (provider / "src" / "lib.zom").write_text(
            "mut answer: i32 = 7;\n", encoding="utf-8"
        )
    else:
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
    if mutable:
        (application / "src" / "main.zom").write_text(
            "fn main() -> i32 { return 0; }\n", encoding="utf-8"
        )
    else:
        (application / "src" / "main.zom").write_text(
            f"import {dependency}::{{answer}};\nfn main() -> i32 {{ return answer; }}\n",
            encoding="utf-8",
        )
    return workspace / "Zom.toml"


def require_diagnostic(
    zomc: str,
    manifest: Path,
    package: str,
    code: str,
    forbidden_codes: tuple[str, ...] = (),
    exact_count: int | None = None,
    update_lock: bool = False,
) -> None:
    exit_code, output = compile_package(zomc, manifest, package, "mir", update_lock)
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
    parser.add_argument("--jobs", type=int, default=None)
    arguments = parser.parse_args()
    if arguments.jobs is not None and arguments.jobs < 1:
        parser.error("--jobs must be at least 1")
    zomc = str(Path(arguments.zomc).resolve(strict=True))

    with tempfile.TemporaryDirectory(prefix="zom-m3a-diagnostics-") as temporary:
        root = Path(temporary)

        def check_package(
            name: str,
            files: dict[str, str],
            code: str,
            forbidden_codes: tuple[str, ...] = (),
            exact_count: int | None = None,
        ) -> None:
            manifest = write_package(root / name, name, files)
            require_diagnostic(
                zomc,
                manifest,
                name,
                code,
                forbidden_codes=forbidden_codes,
                exact_count=exact_count,
            )

        def check_dependency(dependency: str) -> None:
            manifest = write_dependency_workspace(root, dependency, mutable=True)
            require_diagnostic(
                zomc,
                manifest,
                "app",
                "ZOM4190",
                forbidden_codes=("ZOM4099",),
                exact_count=1,
                update_lock=True,
            )

        tasks = [
            lambda: check_package(
                "mutual",
                {
                    "a.zom": "module a;\nimport mutual::b::{b_val};\nlet a_val: i32 = b_val;\nexport { a_val };\n",
                    "b.zom": "module b;\nimport mutual::a::{a_val};\nlet b_val: i32 = a_val;\nexport { b_val };\n",
                    "main.zom": "module mutual;\nimport mutual::a::{a_val};\nfn main() -> i32 { return a_val; }\n",
                },
                "ZOM3011",
            ),
            lambda: check_package(
                "self_import",
                {
                    "a.zom": "module a;\nimport self_import::a::{a_val};\nlet a_val: i32 = 1;\nexport { a_val };\n",
                    "main.zom": "module self_import;\nimport self_import::a::{a_val};\nfn main() -> i32 { return a_val; }\n",
                },
                "ZOM3011",
                exact_count=1,
            ),
            lambda: check_package(
                "reexport",
                {
                    "a.zom": "module a;\nimport reexport::b::{b_val};\nexport reexport::b::{b_val as a_val};\n",
                    "b.zom": "module b;\nimport reexport::a::{a_val};\nlet b_val: i32 = a_val;\nexport { b_val };\n",
                    "main.zom": "module reexport;\nimport reexport::a::{a_val};\nfn main() -> i32 { return a_val; }\n",
                },
                "ZOM3014",
                forbidden_codes=("ZOM3011",),
            ),
            lambda: check_package(
                "initialization",
                {
                    "main.zom": "let a: i32 = b;\nlet b: i32 = a;\nexport { a };\nfn main() -> i32 { return a; }\n",
                },
                "ZOM4185",
            ),
            lambda: check_dependency("aaa"),
            lambda: check_dependency("zzz"),
        ]
        available = max(1, os.cpu_count() or 1)
        requested = 4 if arguments.jobs is None else arguments.jobs
        workers = min(requested, available)
        with ThreadPoolExecutor(max_workers=workers) as executor:
            futures = [executor.submit(task) for task in tasks]
            for future in futures:
                future.result()

    print("Milestone 3a cycle diagnostics reject before MIR with zero incidents")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
