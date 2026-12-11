#!/usr/bin/env python3
"""Check source-located diagnostics through the source-to-MIR CLI."""

import re
import subprocess
import sys


CASES = (
    ("bad_guard", "ZOM4045", 3),
    ("missing_nested_arm", "ZOM4022", 3),
    ("bad_pattern_type", "ZOM4133", 3),
    ("bad_arm_type", "ZOM4009", 3),
    ("bad_array_element", "ZOM4050", 3),
    ("bad_array_length", "ZOM4009", 2),
    ("unknown_enum_qualifier", "ZOM4120", 4),
    ("unknown_enum_variant", "ZOM4037", 4),
)


def main(zomc: str, manifest: str) -> None:
    for target, code, line in CASES:
        result = subprocess.run(
            [zomc, "compile", "--dump-mir", "--manifest-path", manifest,
             "--package", "match_and_arrays", "--bin", target],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, check=False,
        )
        output = re.sub(r"\x1b\[[0-9;]*m", "", result.stdout)
        source = re.escape(target.replace("_", "-") + ".zom")
        located = rf"Error \[{code}\]:[^\n]*\n\s*--> [^\n]*{source}:{line}:\d+\b"
        if (
            result.returncode != 1
            or not re.search(located, output)
            or re.findall(r"Error \[(ZOM\d+)\]", output) != [code]
            or re.search(r"internal compiler error|incident fingerprint", output, re.IGNORECASE)
        ):
            raise AssertionError(f"{target}: expected source diagnostic {code}\n{output}")


if __name__ == "__main__":
    main(*sys.argv[1:])
