#!/usr/bin/env python3
"""Check composite-rvalue diagnostics through the source-to-MIR CLI."""

import re
import subprocess
import sys


CASES = (
    ("bad_tuple_index", 3, "ZOM4037"),
    ("bad_enum_arity", 3, "ZOM4036"),
    ("bad_enum_type", 3, "ZOM4009"),
    ("bad_callable_arity", 2, "ZOM4036"),
    ("bad_callable_type", 2, "ZOM4009"),
)


def main(zomc: str, manifest: str) -> None:
    for target, line, code in CASES:
        result = subprocess.run(
            [zomc, "compile", "--dump-mir", "--manifest-path", manifest,
             "--package", "composite_rvalues", "--bin", target],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, check=False,
        )
        output = re.sub(r"\x1b\[[0-9;]*m", "", result.stdout)
        source = re.escape(target.replace("_", "-") + ".zom")
        located_error = rf"Error \[{code}\]:[^\n]*\n\s*--> [^\n]*{source}:{line}:\d+\b"
        if (
            result.returncode != 1
            or not re.search(located_error, output)
            or re.findall(r"Error \[(ZOM\d+)\]", output) != [code]
            or re.search(r"internal compiler error|incident fingerprint", output, re.IGNORECASE)
        ):
            raise AssertionError(f"{target}: expected source diagnostic {code}\n{output}")


if __name__ == "__main__":
    main(*sys.argv[1:])
