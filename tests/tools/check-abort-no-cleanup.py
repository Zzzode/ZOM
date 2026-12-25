#!/usr/bin/env python3
"""Check that normal G4 drop runs deinit while forced-unwrap abort skips it."""

import subprocess
import sys
import tempfile
from pathlib import Path


def build_binary(
    zomc: str,
    manifest: str,
    cc: str,
    archive: str,
    directory: Path,
    bin_name: str,
    stem: str,
) -> Path:
    obj = directory / f"{stem}.o"
    program = directory / stem
    subprocess.run(
        [
            zomc,
            "compile",
            "--manifest-path",
            manifest,
            "--package",
            "abort_no_cleanup",
            "--bin",
            bin_name,
            "--emit=binary",
            "-o",
            str(obj),
        ],
        cwd=directory,
        check=True,
    )
    entry = Path(archive).with_name("entry.o")
    subprocess.run([cc, entry, obj, archive, "-o", program], cwd=directory, check=True)
    return program


def main() -> None:
    zomc, manifest, cc, archive = sys.argv[1:]
    with tempfile.TemporaryDirectory(prefix="zom-abort-no-cleanup-") as directory:
        workdir = Path(directory)
        normal = build_binary(
            zomc, manifest, cc, archive, workdir, "normal_drop", "normal_drop"
        )
        normal_result = subprocess.run(
            [normal], cwd=workdir, capture_output=True, text=True
        )
        if (
            normal_result.returncode != 0
            or normal_result.stdout
            or normal_result.stderr != "deinit-sentinel\n"
        ):
            raise RuntimeError(
                f"unexpected normal drop positive control result: {normal_result}"
            )

        abort = build_binary(
            zomc, manifest, cc, archive, workdir, "abort_no_cleanup", "abort_no_cleanup"
        )
        result = subprocess.run([abort], cwd=workdir, capture_output=True, text=True)
        expected = (
            "zom: panic: forced-unwrap: main.zom:30:10: "
            "residual = <panic payload unavailable>\n"
        )
        if result.returncode != 101 or result.stdout or result.stderr != expected:
            raise RuntimeError(f"unexpected abort cleanup boundary result: {result}")


if __name__ == "__main__":
    main()
