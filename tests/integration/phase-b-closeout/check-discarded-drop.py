#!/usr/bin/env python3
"""Verify destructor timing and multiplicity through the emitted native object."""

import subprocess
import sys
import tempfile
from pathlib import Path


def main(zomc: str, manifest: str, cc: str) -> None:
    package = Path(manifest).resolve(strict=True)
    driver = package.parent / "discarded-drop-driver.c"
    with tempfile.TemporaryDirectory(prefix="zom-discarded-drop-") as temporary:
        directory = Path(temporary)
        obj = directory / "discarded-drop.o"
        exe = directory / "discarded-drop"
        subprocess.run(
            [
                zomc, "compile", "--manifest-path", str(package), "--package", "phase_b_closeout",
                "--bin", "discarded_drop", "--emit=binary", "-o", str(obj),
            ],
            cwd=directory, check=True,
        )
        subprocess.run([cc, "-std=c11", str(driver), str(obj), "-o", str(exe)],
                       cwd=directory, check=True)
        subprocess.run([str(exe)], cwd=directory, check=True)


if __name__ == "__main__":
    main(*sys.argv[1:])
