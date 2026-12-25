#!/usr/bin/env python3
"""Verify the delivered freestanding allocator object has no external symbols."""

import subprocess
import sys

REQUIRED_DEFINITIONS = ("__zom_alloc", "__zom_free", "zomFreestandingAllocAbort")


def main() -> None:
    obj, nm = sys.argv[1], sys.argv[2]
    undefined_output = subprocess.check_output([nm, "-u", obj], text=True)
    undefined = []
    for line in undefined_output.splitlines():
        fields = line.split()
        if not fields:
            continue
        # `nm -u` reports `U symbol` (and weak undefined entries); any line is
        # an external dependency.
        undefined.append(fields[-1])
    if undefined:
        raise RuntimeError(
            "freestanding allocator object has external dependencies: "
            + ", ".join(sorted(set(undefined)))
        )

    defined_output = subprocess.check_output([nm, "-g", obj], text=True)
    defined = set()
    for line in defined_output.splitlines():
        fields = line.split()
        if len(fields) >= 2 and fields[-2].upper() != "U":
            defined.add(fields[-1])
    missing = [symbol for symbol in REQUIRED_DEFINITIONS if symbol not in defined]
    if missing:
        raise RuntimeError(
            "freestanding allocator object is missing definitions: "
            + ", ".join(missing)
        )
    print(f"freestanding allocator object has no undefined symbols: {obj}")


if __name__ == "__main__":
    main()
