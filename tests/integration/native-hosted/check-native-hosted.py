#!/usr/bin/env python3
"""Verify hosted ZOM programs link against libc and receive args/env through main.

Each positive case runs through the real `zomc run` pipeline under a controlled
environment: the program sees only the variables this driver sets, receives the
forwarded argument vector (including an empty argument), and returns its exit
status. Negative cases assert an unsupported main signature fails closed without
leaving artifacts.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import os
import subprocess
import tempfile
from pathlib import Path

PACKAGE = Path(__file__).resolve().parent


def run_case(
    zomc: str,
    manifest: str,
    binary: str,
    arguments: list[str],
    environment: dict[str, str],
    work_directory: Path,
    optimization: str,
) -> tuple[int, str, str]:
    command = [
        zomc,
        "run",
        "-O",
        optimization,
        "--manifest-path",
        manifest,
        "--package",
        "native_hosted",
        "--bin",
        binary,
    ]
    if arguments:
        command.append("--")
        command.extend(arguments)
    result = subprocess.run(
        command,
        cwd=work_directory,
        env=environment,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        check=False,
    )
    return result.returncode, result.stdout, result.stderr


def expect_success(
    zomc: str,
    manifest: str,
    binary: str,
    arguments: list[str],
    expected_stdout: str,
    expected_exit: int,
    environment: dict[str, str],
    work_directory: Path,
    optimization: str,
) -> None:
    code, stdout, stderr = run_case(
        zomc, manifest, binary, arguments, environment, work_directory, optimization
    )
    if code != expected_exit or stdout != expected_stdout:
        raise RuntimeError(
            f"{binary} -O{optimization} args={arguments!r} failed: "
            f"rc={code} (expected {expected_exit})\nstdout={stdout!r}\nstderr={stderr!r}"
        )


def expect_reject(
    zomc: str,
    manifest: str,
    binary: str,
    environment: dict[str, str],
    work_directory: Path,
) -> None:
    code, stdout, stderr = run_case(
        zomc, manifest, binary, [], environment, work_directory, "0"
    )
    output = stdout + stderr
    if code == 0 or "no supported entry function lowers to the reserved" not in output:
        raise RuntimeError(
            f"{binary} unexpectedly ran instead of failing closed: rc={code}\n{output}"
        )


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--zomc", required=True)
    arguments = parser.parse_args()
    zomc = str(Path(arguments.zomc).resolve(strict=True))
    manifest = str((PACKAGE / "Zom.toml").resolve(strict=True))
    with tempfile.TemporaryDirectory(prefix="zom-native-hosted-") as temporary:
        root = Path(temporary)
        run_root = root / "run"
        work_directory = root / "work"
        run_root.mkdir()
        work_directory.mkdir()
        environment = {
            "TMPDIR": str(run_root),
            "ZOM_F7_ENV": "ok",
            "ZOM_F7_EMPTY": "",
        }
        if "LLVM_PROFILE_FILE" in os.environ:
            environment["LLVM_PROFILE_FILE"] = os.environ["LLVM_PROFILE_FILE"]
        cases = []
        case_index = 0
        for optimization in ("0", "2"):
            for binary, arguments, stdout, exit_status in (
                ("libc_io", [], "hello\n", 0),
                ("args_env", [], "", 0),
                ("args_env", ["alpha", "", "gamma"], "", 0),
                ("args_env", ["alpha", "", "delta"], "", 21),
                ("argc_exit", [], "", 1),
                ("argc_exit", ["", ""], "", 3),
                ("aggregate_copy", [], "", 0),
            ):
                case_work = work_directory / f"case-{case_index}"
                case_work.mkdir()
                case_index += 1
                cases.append(
                    (
                        expect_success,
                        (
                            zomc, manifest, binary, arguments, stdout, exit_status,
                            environment, case_work, optimization,
                        ),
                    )
                )
        for binary in ("bad_main_argc", "bad_main_argv"):
            case_work = work_directory / f"case-{case_index}"
            case_work.mkdir()
            case_index += 1
            cases.append(
                (expect_reject, (zomc, manifest, binary, environment, case_work))
            )
        with concurrent.futures.ThreadPoolExecutor(max_workers=4) as executor:
            futures = [
                executor.submit(function, *arguments) for function, arguments in cases
            ]
            for future in futures:
                future.result()
        for case_work in work_directory.iterdir():
            if any(case_work.iterdir()):
                raise RuntimeError(
                    "native hosted run left an artifact in the working directory"
                )
        if any(run_root.iterdir()):
            raise RuntimeError("native hosted run left a temporary run directory")
    print("native hosted programs linked, ran with forwarded args/env, and rejected invalid entries")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
