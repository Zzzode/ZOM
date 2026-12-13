#!/usr/bin/env python3
"""Require source diagnostics without a compiler incident for invalid closures."""

import re
import subprocess
import sys
from pathlib import Path


CASES = (
    ("escaping_capture", "ZOM4099", 2),
    ("immutable_capture", "ZOM4024", 4),
    ("use_after_capture", "ZOM4056", 8),
    ("call_twice", "ZOM4056", 9),
    ("bad_arity", "ZOM4009", 3),
    ("bad_type", "ZOM4009", 3),
    ("generic_closure", "ZOM4099", 2),
    ("raising_closure", "ZOM4099", 2),
    ("unannotated_closure", "ZOM4099", 2),
    ("conflicting_capture", "ZOM4059", 4),
)


def main(zomc: str, manifest: str, case_name: str | None = None) -> None:
    cases = CASES if case_name is None else [case for case in CASES if case[0] == case_name]
    if not cases:
        raise SystemExit(f"unknown closure diagnostic case: {case_name}")
    for target, code, line in cases:
        result = subprocess.run(
            [
                zomc, "compile", "--dump-mir", "--manifest-path", manifest,
                "--package", "closures_and_captures", "--bin", target,
            ],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, check=False,
        )
        output = re.sub(r"\x1b\[[0-9;]*m", "", result.stdout)
        source = re.escape(Path(target.replace("_", "-")).with_suffix(".zom").name)
        location = rf"Error \[{code}\]:[^\n]*\n\s*--> [^\n]*{source}:{line}:\d+\b"
        errors = re.findall(r"Error \[(ZOM\d+)\]", output)
        if (
            result.returncode != 1
            or errors != [code]
            or not re.search(location, output)
            or re.search(r"internal compiler error|incident fingerprint", output, re.IGNORECASE)
        ):
            raise AssertionError(f"{target}: expected {code} on source line {line}\n{output}")


if __name__ == "__main__":
    main(*sys.argv[1:])
