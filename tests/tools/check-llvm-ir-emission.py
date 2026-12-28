#!/usr/bin/env python3
"""RFC 0071 Layer 3a seam test: `zomc compile --emit=llvm-ir` contract.

The driver exercises the real compiler CLI in both backend configurations:

- With the LLVM backend built, `--emit=llvm-ir` emits deterministic textual
  LLVM IR to `-o <file>` and to stdout for -O0, -O1, -O2, and -O3, honors
  `--target`, and remains parseable and verifiable by `llvm-as` and `opt`.
- With the LLVM backend disabled, `--emit=llvm-ir` fails closed with the
  `llvm-ir-emission-unavailable` operational failure and creates no artifact.
- An unknown `--emit` mode is rejected without writing an artifact in either
  configuration.

The check also confirms that `--emit=binary` still emits a host object. This
is a CLI process-contract test rather than a source-text assertion.
"""

from __future__ import annotations

import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path


EMIT_DISABLED_MARKER = "error: operational failure [backend]: llvm-ir-emission-unavailable"
INVALID_EMIT_MARKER = "Invalid output type"
HOST_MAGIC = b"\xcf\xfa\xed\xfe" if sys.platform == "darwin" else b"\x7fELF"


def run_command(
    command: list[str], cwd: Path, profile_path: Path
) -> tuple[int, bytes, bytes]:
    environment = dict(os.environ)
    environment.setdefault("LLVM_PROFILE_FILE", str(profile_path))
    result = subprocess.run(
        command,
        cwd=cwd,
        env=environment,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        check=False,
    )
    return result.returncode, result.stdout, result.stderr


def compile_command(
    zomc: str,
    manifest: str,
    package: str,
    binary: str,
    emit: str,
    extra: list[str],
) -> list[str]:
    return [
        zomc,
        "compile",
        "--manifest-path",
        manifest,
        "--package",
        package,
        "--bin",
        binary,
        "--emit",
        emit,
        *extra,
    ]


def require_ir_text(data: bytes, label: str) -> str:
    if not data:
        raise RuntimeError(f"{label}: emitted LLVM IR is empty")
    if data.startswith(HOST_MAGIC):
        raise RuntimeError(f"{label}: emitted LLVM IR looks like a binary object")
    text = data.decode("ascii")
    if not text.startswith("; ModuleID") or "@" not in text:
        raise RuntimeError(f"{label}: output does not look like textual LLVM IR")
    if "define " not in text or "target triple = " not in text:
        raise RuntimeError(f"{label}: emitted LLVM IR lacks define or target triple")
    return text


def validate_with_llvm(
    llvm_as: str, opt: str, ll_file: Path, bitcode: Path, label: str
) -> None:
    if llvm_as:
        proc = subprocess.run(
            [llvm_as, str(ll_file), "-o", str(bitcode)],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            check=False,
        )
        if proc.returncode != 0:
            raise RuntimeError(
                f"{label}: llvm-as rejected emitted IR: rc={proc.returncode}\n"
                f"{proc.stdout.decode(errors='replace')}{proc.stderr.decode(errors='replace')}"
            )
        if not bitcode.is_file() or bitcode.stat().st_size == 0:
            raise RuntimeError(f"{label}: llvm-as produced no bitcode")
    if opt:
        proc = subprocess.run(
            [opt, "-passes=verify", "-disable-output", str(ll_file)],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            check=False,
        )
        if proc.returncode != 0:
            raise RuntimeError(
                f"{label}: opt verification rejected emitted IR: rc={proc.returncode}\n"
                f"{proc.stdout.decode(errors='replace')}{proc.stderr.decode(errors='replace')}"
            )


def check_backend_on(
    zomc: str,
    manifest: str,
    package: str,
    binary: str,
    profile_path: Path,
    llvm_as: str,
    opt: str,
) -> None:
    extract = tempfile.TemporaryDirectory(prefix="zom-llvm-ir-emission-")
    with extract as temporary:
        root = Path(temporary)
        emitted_bytes: dict[str, bytes] = {}
        emitted_paths: dict[str, Path] = {}
        for opt_level in ("-O0", "-O1", "-O2", "-O3"):
            case_dir = root / f"file{opt_level}"
            case_dir.mkdir()
            output = case_dir / "module.ll"
            command = compile_command(
                zomc,
                manifest,
                package,
                binary,
                "llvm-ir",
                [opt_level, "-o", str(output)],
            )
            rc, stdout, stderr = run_command(command, case_dir, profile_path)
            if rc != 0:
                raise RuntimeError(
                    f"emit=llvm-ir {opt_level} file output failed: rc={rc}\n"
                    f"{stdout.decode(errors='replace')}{stderr.decode(errors='replace')}"
                )
            if stdout:
                raise RuntimeError(
                    f"emit=llvm-ir {opt_level} file output wrote unexpected stdout bytes"
                )
            if not output.is_file():
                raise RuntimeError(f"emit=llvm-ir {opt_level} wrote no output file")
            data = output.read_bytes()
            require_ir_text(data, f"emit=llvm-ir {opt_level} file")
            emitted_bytes[opt_level] = data
            emitted_paths[opt_level] = output
            validate_with_llvm(
                llvm_as,
                opt,
                output,
                case_dir / "module.bc",
                f"emit=llvm-ir {opt_level}",
            )

        stdout_dir = root / "stdout"
        stdout_dir.mkdir()
        rc, stdout, stderr = run_command(
            compile_command(
                zomc,
                manifest,
                package,
                binary,
                "llvm-ir",
                ["-O0"],
            ),
            stdout_dir,
            profile_path,
        )
        if rc != 0:
            raise RuntimeError(
                f"emit=llvm-ir stdout failed: rc={rc}\n"
                f"{stdout.decode(errors='replace')}{stderr.decode(errors='replace')}"
            )
        if stderr:
            raise RuntimeError("emit=llvm-ir stdout wrote unexpected stderr bytes")
        require_ir_text(stdout, "emit=llvm-ir stdout")
        if stdout != emitted_bytes["-O0"]:
            raise RuntimeError("emit=llvm-ir stdout differs from -O0 file output")
        if any(stdout_dir.iterdir()):
            raise RuntimeError("emit=llvm-ir stdout created an artifact")

        for opt_level in ("-O0", "-O2"):
            repeat_dir = root / f"repeat{opt_level}"
            repeat_dir.mkdir()
            output = repeat_dir / "module.ll"
            rc, stdout, stderr = run_command(
                compile_command(
                    zomc,
                    manifest,
                    package,
                    binary,
                    "llvm-ir",
                    [opt_level, "-o", str(output)],
                ),
                repeat_dir,
                profile_path,
            )
            if rc != 0:
                raise RuntimeError(
                    f"emit=llvm-ir {opt_level} determinism compile failed: rc={rc}\n"
                    f"{stdout.decode(errors='replace')}{stderr.decode(errors='replace')}"
                )
            if output.read_bytes() != emitted_bytes[opt_level]:
                raise RuntimeError(
                    f"emit=llvm-ir {opt_level} output is not deterministic across processes"
                )

        target_dir = root / "target"
        target_dir.mkdir()
        target_output = target_dir / "arm.ll"
        rc, stdout, stderr = run_command(
            compile_command(
                zomc,
                manifest,
                package,
                binary,
                "llvm-ir",
                [
                    "-O2",
                    "--target",
                    "aarch64-unknown-linux-gnu",
                    "-o",
                    str(target_output),
                ],
            ),
            target_dir,
            profile_path,
        )
        if rc != 0:
            raise RuntimeError(
                f"emit=llvm-ir cross-target failed: rc={rc}\n"
                f"{stdout.decode(errors='replace')}{stderr.decode(errors='replace')}"
            )
        target_text = require_ir_text(target_output.read_bytes(), "emit=llvm-ir aarch64")
        if 'target triple = "aarch64-unknown-linux-gnu"' not in target_text:
            raise RuntimeError("emit=llvm-ir cross-target did not honor --target")
        validate_with_llvm(
            llvm_as,
            opt,
            target_output,
            target_dir / "arm.bc",
            "emit=llvm-ir aarch64",
        )

        binary_dir = root / "binary"
        binary_dir.mkdir()
        object_path = binary_dir / "module.o"
        rc, stdout, stderr = run_command(
            compile_command(
                zomc,
                manifest,
                package,
                binary,
                "binary",
                ["-o", str(object_path)],
            ),
            binary_dir,
            profile_path,
        )
        if rc != 0:
            raise RuntimeError(
                f"emit=binary sanity compile failed: rc={rc}\n"
                f"{stdout.decode(errors='replace')}{stderr.decode(errors='replace')}"
            )
        object_bytes = object_path.read_bytes()
        if not object_bytes or object_bytes[:4] != HOST_MAGIC:
            raise RuntimeError("emit=binary sanity output is not a host object")

        invalid_dir = root / "invalid"
        invalid_dir.mkdir()
        invalid_output = invalid_dir / "bad.ll"
        rc, stdout, stderr = run_command(
            compile_command(
                zomc,
                manifest,
                package,
                binary,
                "not-a-mode",
                ["-o", str(invalid_output)],
            ),
            invalid_dir,
            profile_path,
        )
        combined = (stdout + stderr).decode(errors="replace")
        if rc == 0 or INVALID_EMIT_MARKER not in combined:
            raise RuntimeError(
                f"invalid --emit mode was not rejected: rc={rc}\n{combined}"
            )
        if invalid_output.exists():
            raise RuntimeError("invalid --emit mode left an output artifact")


def check_backend_off(
    zomc: str,
    manifest: str,
    package: str,
    binary: str,
    profile_path: Path,
) -> None:
    with tempfile.TemporaryDirectory(prefix="zom-llvm-ir-disabled-") as temporary:
        root = Path(temporary)
        for label in ("file", "stdout"):
            case_dir = root / label
            case_dir.mkdir()
            output = case_dir / "module.ll"
            extra = ["-o", str(output)] if label == "file" else []
            command = compile_command(
                zomc, manifest, package, binary, "llvm-ir", extra
            )
            rc, stdout, stderr = run_command(command, case_dir, profile_path)
            combined = (stdout + stderr).decode(errors="replace")
            if rc == 0 or EMIT_DISABLED_MARKER not in combined:
                raise RuntimeError(
                    f"backend-off emit=llvm-ir {label} did not fail closed: "
                    f"rc={rc}\n{combined}"
                )
            if "define " in stdout.decode(errors="replace"):
                raise RuntimeError("backend-off emit=llvm-ir emitted IR text")
            if output.exists() or any(
                path != output for path in case_dir.iterdir()
            ):
                raise RuntimeError(
                    f"backend-off emit=llvm-ir {label} left an artifact"
                )

        invalid_dir = root / "invalid"
        invalid_dir.mkdir()
        invalid_output = invalid_dir / "bad.ll"
        rc, stdout, stderr = run_command(
            compile_command(
                zomc,
                manifest,
                package,
                binary,
                "not-a-mode",
                ["-o", str(invalid_output)],
            ),
            invalid_dir,
            profile_path,
        )
        combined = (stdout + stderr).decode(errors="replace")
        if rc == 0 or INVALID_EMIT_MARKER not in combined:
            raise RuntimeError(
                f"backend-off invalid --emit mode was not rejected: rc={rc}\n{combined}"
            )
        if invalid_output.exists():
            raise RuntimeError("backend-off invalid --emit mode left an artifact")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--zomc", required=True)
    parser.add_argument("--manifest", required=True)
    parser.add_argument("--package", required=True)
    parser.add_argument("--bin", required=True)
    parser.add_argument("--backend-available", action="store_true")
    parser.add_argument("--llvm-as", default="")
    parser.add_argument("--opt", default="")
    arguments = parser.parse_args()

    zomc = str(Path(arguments.zomc).resolve(strict=True))
    manifest = str(Path(arguments.manifest).resolve(strict=True))
    with tempfile.TemporaryDirectory(prefix="zom-llvm-ir-profile-") as profile_temporary:
        profile_path = Path(profile_temporary) / "llvm-ir.profraw"
        if arguments.backend_available:
            check_backend_on(
                zomc,
                manifest,
                arguments.package,
                arguments.bin,
                profile_path,
                arguments.llvm_as,
                arguments.opt,
            )
            print("emit=llvm-ir backend-on contract passed")
        else:
            check_backend_off(
                zomc,
                manifest,
                arguments.package,
                arguments.bin,
                profile_path,
            )
            print("emit=llvm-ir backend-off fail-closed contract passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
