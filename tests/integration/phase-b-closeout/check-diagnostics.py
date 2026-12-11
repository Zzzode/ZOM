#!/usr/bin/env python3
"""Require one source error and no compiler incident for each rejected body."""

import re
import subprocess
import sys


CASES = (
    ("missing_function_return", "ZOM4009", 1),
    ("missing_closure_return", "ZOM4009", 2),
    ("unsupported_spawn", "ZOM4095", 4),
    ("module_expression", "ZOM4098", 3),
)


def main(zomc: str, manifest: str) -> None:
    for target, code, line in CASES:
        result = subprocess.run(
            [
                zomc, "compile", "--dump-mir", "--manifest-path", manifest,
                "--package", "phase_b_closeout", "--bin", target,
            ],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, check=False,
        )
        output = re.sub(r"\x1b\[[0-9;]*m", "", result.stdout)
        source = re.escape(f"{target.replace('_', '-')}.zom")
        location = rf"Error \[{code}\]:[^\n]*\n\s*--> [^\n]*{source}:{line}:\d+\b"
        if (
            result.returncode != 1
            or re.findall(r"Error \[(ZOM\d+)\]", output) != [code]
            or not re.search(location, output)
            or re.search(r"internal compiler error|incident fingerprint", output, re.IGNORECASE)
        ):
            raise AssertionError(f"{target}: expected {code} on source line {line}\n{output}")


if __name__ == "__main__":
    main(*sys.argv[1:])
