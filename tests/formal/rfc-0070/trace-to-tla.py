#!/usr/bin/env python3
"""Convert a structural NDJSON protocol trace into a TLA+ constant module.

The converter parses JSON records only.  It does not match source text or log
patterns and does not decide whether a trace is valid; TLC replays the emitted
event sequence through ModuleInitializationCore transitions.
"""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import sys
from typing import Any


EVENT_KEY = "event"
REQUIRED_FIRST_KEYS = (
    "scenario",
    "expectedStage",
    "expectedExitCode",
    "expectedDiagnostic",
)


def tla_string(value: str) -> str:
    escaped = value.replace("\\", "\\\\").replace('"', '\\"')
    return f'"{escaped}"'


def emit_constant_sequence(name: str, values: list[str]) -> str:
    if not values:
        return f"{name} == <<>>"
    return f"{name} == <<\n    " + ",\n    ".join(tla_string(v) for v in values) + "\n>>"


def load_trace(path: Path) -> tuple[dict[str, Any], list[dict[str, Any]]]:
    records: list[dict[str, Any]] = []
    with path.open("r", encoding="utf-8", newline="\n") as handle:
        for line_number, raw_line in enumerate(handle, start=1):
            line = raw_line.strip()
            if not line:
                continue
            try:
                record = json.loads(line)
            except json.JSONDecodeError as error:
                raise ValueError(
                    f"{path}:{line_number}: invalid JSON: {error.msg}"
                ) from error
            if not isinstance(record, dict):
                raise ValueError(
                    f"{path}:{line_number}: every trace record must be a JSON object"
                )
            event = record.get(EVENT_KEY)
            if not isinstance(event, str) or not event:
                raise ValueError(
                    f"{path}:{line_number}: event must be a non-empty string"
                )
            records.append(record)

    if not records:
        raise ValueError(f"{path}: trace contains no records")

    first = records[0]
    for key in REQUIRED_FIRST_KEYS:
        if key not in first:
            raise ValueError(f"{path}: first record is missing {key!r}")
    if not isinstance(first["scenario"], str) or not first["scenario"]:
        raise ValueError(f"{path}: scenario must be a non-empty string")
    if not isinstance(first["expectedStage"], str) or not first["expectedStage"]:
        raise ValueError(f"{path}: expectedStage must be a non-empty string")
    if not isinstance(first["expectedExitCode"], int) or isinstance(
        first["expectedExitCode"], bool
    ):
        raise ValueError(f"{path}: expectedExitCode must be an integer")
    if not isinstance(first["expectedDiagnostic"], str):
        raise ValueError(f"{path}: expectedDiagnostic must be a string")
    if first[EVENT_KEY] != "begin":
        raise ValueError(f"{path}: first event must be 'begin'")

    for index, record in enumerate(records, start=1):
        for key in ("module", "action", "ordinal", "code", "exitCode"):
            if key in record and not isinstance(record[key], (int, str, bool)):
                raise ValueError(
                    f"{path}:{index}: field {key!r} must be a scalar"
                )

    return first, records


def render(path: Path) -> str:
    first, records = load_trace(path)
    events = [record[EVENT_KEY] for record in records]
    lines = [
        "---- MODULE GeneratedTrace ----",
        "EXTENDS Integers",
        "",
        f"TraceScenario == {tla_string(first['scenario'])}",
        emit_constant_sequence("TraceEvents", events),
        f"TraceExpectedStage == {tla_string(first['expectedStage'])}",
        f"TraceExpectedExitCode == {first['expectedExitCode']}",
        f"TraceExpectedDiagnostic == {tla_string(first['expectedDiagnostic'])}",
        f"TraceSource == {tla_string(path.name)}",
        "",
        "====",
        "",
    ]
    return "\n".join(lines)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()

    try:
        content = render(args.input)
    except (OSError, ValueError) as error:
        print(f"trace conversion failed: {error}", file=sys.stderr)
        return 1

    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(content, encoding="ascii", newline="\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
