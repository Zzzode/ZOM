#!/usr/bin/env python3
"""Normalize an LLVM LCOV report and verify the coverage published by CI."""

import argparse
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
SANDBOX = "compiler/package/linux-native-sandbox-platform.cc"
ZC_HEADERS_WITHOUT_LINUX_RUNTIME_CODE = {
    # Declarations and compile-time constants.
    "async/async-io-internal.h",
    "core/glob-filter.h",
    "core/thread.h",
    "core/time.h",
    # Windows declarations and platform guards.
    "async/async-win32.h",
    "core/win32-api-version.h",
    "core/windows-sanity.h",
}
REQUIRED = {
    "unittests": (
        "compiler/basic/io-utils.cc",
        "compiler/checker/diagnostics/borrow-interface-diagnostic-projector.cc",
        "compiler/diagnostics/incident/diagnostic-incident-projector.cc",
        "libraries/zc/core/units.cc",
        "libraries/zc/tls/tls.cc",
        "libraries/zc/zip/brotli.cc",
        "libraries/zc/zip/gzip.cc",
        "runtime/drop.c",
        "runtime/memory-linux.c",
        "runtime/panic.c",
        "runtime/process.c",
    ),
    "backend-llvm": (
        "compiler/backend/llvm/llvm-c-abi.cc",
        "compiler/backend/llvm/llvm-translator.cc",
    ),
    "linux-sandbox": (SANDBOX, "runtime/task/task-linux.c"),
}


def in_scope(lane: str, path: str) -> bool:
    if lane == "backend-llvm":
        return path.startswith("compiler/backend/llvm/")
    if lane == "linux-sandbox":
        return path == SANDBOX or path.startswith("runtime/")
    return True


def normalize(lane: str, source: Path, output: Path) -> None:
    records: dict[str, str] = {}
    counts: dict[str, tuple[int, int]] = {}
    for record in source.read_text(encoding="utf-8").split("end_of_record\n"):
        if not record.strip():
            continue
        lines = record.splitlines()
        source_line = next(i for i, line in enumerate(lines) if line.startswith("SF:"))
        path = ROOT / lines[source_line][3:]
        if not path.is_relative_to(ROOT):
            continue
        relative = path.relative_to(ROOT).as_posix()
        if not in_scope(lane, relative):
            continue
        lines[source_line] = f"SF:{relative}"
        if relative in records:
            raise ValueError(f"duplicate LCOV record for {relative}")
        records[relative] = "\n".join(lines) + "\nend_of_record\n"
        hits = [int(line[3:].split(",")[1]) for line in lines if line.startswith("DA:")]
        counts[relative] = (sum(count > 0 for count in hits), len(hits))

    missing = [path for path in REQUIRED[lane] if not counts.get(path, (0, 0))[0]]
    if missing:
        raise ValueError(f"missing or unexecuted LCOV sources: {', '.join(missing)}")

    for path in REQUIRED[lane]:
        covered, total = counts[path]
        print(f"{path}: {covered}/{total} lines hit")
    if lane == "linux-sandbox":
        child_hits = [
            int(line[5:].split(",", 1)[0])
            for line in records[SANDBOX].splitlines()
            if line.startswith("FNDA:") and "runChild" in line
        ]
        if not any(child_hits):
            raise ValueError("continuous coverage missed the sandbox namespace child")
        print(f"sandbox namespace child: {sum(child_hits)} entries recorded")
    if lane == "unittests":
        zc = ROOT / "libraries/zc"
        headers = sorted(
            path.relative_to(zc)
            for path in zc.rglob("*.h")
            if path.relative_to(zc).parts[0] not in {"unittests", "ztest"}
        )
        mapped = 0
        unexecuted = []
        for header in headers:
            path = (zc.relative_to(ROOT) / header).as_posix()
            if path in counts:
                mapped += 1
                covered, total = counts[path]
                print(f"{path}: {covered}/{total} lines hit")
            else:
                covered = 0
                print(f"{path}: no coverage mapping")
            if not covered and header.as_posix() not in ZC_HEADERS_WITHOUT_LINUX_RUNTIME_CODE:
                unexecuted.append(path)
        print(f"ZC headers with coverage mappings: {mapped}/{len(headers)}")
        if unexecuted:
            raise ValueError(f"missing or unexecuted ZC headers: {', '.join(unexecuted)}")

    output.write_text("".join(records[path] for path in sorted(records)), encoding="utf-8")
    print(f"Validated {len(records)} source records in {output}")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("lane", choices=REQUIRED)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    try:
        normalize(args.lane, args.source, args.output)
    except (OSError, ValueError) as error:
        parser.exit(1, f"LCOV validation failed: {error}\n")


if __name__ == "__main__":
    main()
