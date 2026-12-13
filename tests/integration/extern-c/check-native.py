#!/usr/bin/env python3
"""Call one ZOM function from C and verify the callbacks into the C driver."""

import argparse
from pathlib import Path
import subprocess
import sys
import tempfile


EXPECTED = {
    "roundtrip": (
        "return=42 memory=25 source=8 trace=17,8,17,25,25\n"
        "return=-20 memory=-8 source=4 trace=-12,4,-12,-8,-8\n"
    ),
    "scalars": "scalar return=42\n",
}


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("zomc", type=Path)
    parser.add_argument("cc")
    parser.add_argument("case", choices=EXPECTED)
    args = parser.parse_args()
    package = Path(__file__).resolve().parent
    symbol = ("_" if sys.platform == "darwin" else "") + "zom.function.0"
    with tempfile.TemporaryDirectory(prefix="zom-extern-") as directory:
        obj = Path(directory) / "source.o"
        exe = Path(directory) / "driver"
        subprocess.run(
            [str(args.zomc.resolve(strict=True)), "compile", "--manifest-path",
             str(package / "Zom.toml"), "--package", "extern_c", "--bin", args.case,
             "--emit=binary", "-o", str(obj)], cwd=directory, check=True,
        )
        subprocess.run(
            [args.cc, "-std=c11", "-O2", f'-DENTRY_SYMBOL="{symbol}"',
             str(package / f"{args.case}-driver.c"), str(obj), "-o", str(exe)],
            cwd=directory, check=True,
        )
        output = subprocess.check_output([str(exe)], text=True, cwd=directory)
        if output != EXPECTED[args.case]:
            raise AssertionError(f"Unexpected {args.case} output: {output!r}")
        print(output, end="")


if __name__ == "__main__":
    main()
