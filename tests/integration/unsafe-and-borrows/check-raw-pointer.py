#!/usr/bin/env python3
"""Check unsafe diagnostics and call the emitted raw-pointer function from C."""

import argparse
import subprocess
import tempfile
from pathlib import Path


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--zomc", required=True)
    parser.add_argument("--manifest", required=True, type=Path)
    parser.add_argument("--cc")
    args = parser.parse_args()
    manifest = args.manifest.resolve(strict=True)
    compile_bin = [
        args.zomc, "compile", "--manifest-path", str(manifest), "--package", "unsafe_and_borrows",
        "--bin",
    ]
    with tempfile.TemporaryDirectory(prefix="zom-unsafe-borrows-") as temporary:
        directory = Path(temporary)
        if args.cc is None:
            result = subprocess.run(
                [*compile_bin, "reject_unacknowledged_raw_dereference", "--check"],
                cwd=directory, capture_output=True, text=True, check=False,
            )
            output = result.stdout + result.stderr
            if result.returncode != 1 or "Error [ZOM4069]" not in output:
                raise SystemExit(f"expected a raw pointer unsafe diagnostic, got {result.returncode}\n{output}")
            return

        obj = directory / "raw-pointer.o"
        exe = directory / "raw-pointer-test"
        subprocess.run(
            [*compile_bin, "raw_pointer_control_flow", "--emit=binary", "-o", str(obj)],
            cwd=directory, check=True,
        )
        subprocess.run(
            [args.cc, "-std=c11", str(manifest.parent / "raw-pointer-driver.c"), str(obj), "-o", str(exe)],
            cwd=directory, check=True,
        )
        subprocess.run([str(exe)], cwd=directory, check=True)


if __name__ == "__main__":
    main()
