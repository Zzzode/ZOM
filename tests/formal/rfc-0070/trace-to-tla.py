#!/usr/bin/env python3
"""Convert a structural NDJSON protocol trace into a TLA+ constant module.

The converter parses JSON records only.  It does not match source text or log
patterns and does not decide whether a trace is valid; TLC replays the emitted
event sequence through ModuleInitializationCore transitions.  Every record's
event label is cross-validated against its structured payload fields fail
closed before conversion.
"""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import sys
import tempfile
from typing import Any


EVENT_KEY = "event"
REQUIRED_FIRST_KEYS = (
    "scenario",
    "expectedStage",
    "expectedExitCode",
    "expectedDiagnostic",
)
POSITIVE_SUFFIX = re.compile(r"[1-9][0-9]*")
INTEGER_SUFFIX = re.compile(r"-?[0-9]+")
LIVE_INIT_SYMBOL = re.compile(r"zom\.module\.init\.[0-9a-f]{64}")


def tla_string(value: str) -> str:
    escaped = value.replace("\\", "\\\\").replace('"', '\\"')
    return f'"{escaped}"'


def emit_constant_sequence(name: str, values: list[str]) -> str:
    if not values:
        return f"{name} == <<>>"
    return f"{name} == <<\n    " + ",\n    ".join(tla_string(v) for v in values) + "\n>>"


def is_int_not_bool(value: Any) -> bool:
    return isinstance(value, int) and not isinstance(value, bool)


def require_int_field(
    path: Path,
    line_number: int,
    event: str,
    record: dict[str, Any],
    key: str,
    expected: int | None = None,
    non_negative: bool = False,
) -> None:
    if key not in record:
        raise ValueError(
            f"{path}:{line_number}: event {event!r} requires field {key!r}"
        )
    value = record[key]
    if not is_int_not_bool(value):
        raise ValueError(
            f"{path}:{line_number}: event {event!r} field {key!r} must be an integer"
        )
    if expected is not None and value != expected:
        raise ValueError(
            f"{path}:{line_number}: event {event!r} field {key!r} is {value} "
            f"but the label requires {expected}"
        )
    if non_negative and value < 0:
        raise ValueError(
            f"{path}:{line_number}: event {event!r} field {key!r} must be non-negative"
        )


def require_string_match(
    path: Path,
    line_number: int,
    event: str,
    record: dict[str, Any],
    key: str,
    expected: str,
) -> None:
    if key not in record:
        raise ValueError(
            f"{path}:{line_number}: event {event!r} requires field {key!r}"
        )
    value = record[key]
    if not isinstance(value, str) or value != expected:
        raise ValueError(
            f"{path}:{line_number}: event {event!r} field {key!r} must equal "
            f"{expected!r}"
        )


def validate_event(path: Path, line_number: int, record: dict[str, Any]) -> None:
    event = record[EVENT_KEY]
    location = f"{path}:{line_number}: event {event!r}"

    if event in ("gate:import:pass", "gate:init:pass", "plan:verified"):
        return

    if event == "object:no-coordinator":
        if "dynamicActions" in record:
            value = record["dynamicActions"]
            if not is_int_not_bool(value) or value != 0:
                raise ValueError(
                    f"{location} requires dynamicActions to be integer 0"
                )
        if "coordinatorEmitted" in record and record["coordinatorEmitted"] is not False:
            raise ValueError(
                f"{location} requires coordinatorEmitted to be boolean false"
            )
        return

    if event == "coordinator:emit":
        if "coordinator" in record:
            value = record["coordinator"]
            if not isinstance(value, str) or not value:
                raise ValueError(
                    f"{location} requires coordinator to be a non-empty string"
                )
        return

    if event.startswith("module:call:"):
        suffix = event[len("module:call:") :]
        if not POSITIVE_SUFFIX.fullmatch(suffix):
            raise ValueError(f"{location} has a malformed module identifier suffix")
        module_id = int(suffix)
        require_int_field(path, line_number, event, record, "module", expected=module_id)
        if "symbol" in record:
            symbol = record["symbol"]
            legacy = f"zom.module.init.digest-{module_id}"
            if not isinstance(symbol, str) or not symbol:
                raise ValueError(
                    f"{location} requires field 'symbol' to be a non-empty string"
                )
            if symbol != legacy and not LIVE_INIT_SYMBOL.fullmatch(symbol):
                raise ValueError(
                    f"{location} field 'symbol' must equal {legacy!r} or match "
                    "zom.module.init.<64 lowercase hex digits>"
                )
        return

    if event.startswith("module:complete:"):
        suffix = event[len("module:complete:") :]
        if not POSITIVE_SUFFIX.fullmatch(suffix):
            raise ValueError(f"{location} has a malformed module identifier suffix")
        module_id = int(suffix)
        require_int_field(path, line_number, event, record, "module", expected=module_id)
        return

    if event.startswith("action:complete:"):
        suffix = event[len("action:complete:") :]
        if not POSITIVE_SUFFIX.fullmatch(suffix):
            raise ValueError(f"{location} has a malformed action identifier suffix")
        action_id = int(suffix)
        require_int_field(path, line_number, event, record, "action", expected=action_id)
        for field in ("sourceOrdinal", "ordinal", "byteStart"):
            if field in record:
                require_int_field(
                    path, line_number, event, record, field, non_negative=True
                )
        if "orderingKeyBytes" in record:
            value = record["orderingKeyBytes"]
            if not isinstance(value, list) or not all(
                is_int_not_bool(item) and 0 <= item <= 255 for item in value
            ):
                raise ValueError(
                    f"{location} requires orderingKeyBytes to be a list of "
                    "integers in 0..255"
                )
        return

    if event.startswith("diagnostic:"):
        code = event[len("diagnostic:") :]
        if not code:
            raise ValueError(f"{location} requires a non-empty diagnostic code")
        require_string_match(path, line_number, event, record, "code", code)
        return

    if event.startswith("panic:exit:") or event.startswith("coordinator:return:"):
        prefix = (
            "panic:exit:" if event.startswith("panic:exit:") else "coordinator:return:"
        )
        suffix = event[len(prefix) :]
        if not INTEGER_SUFFIX.fullmatch(suffix):
            raise ValueError(f"{location} has a malformed exit code suffix")
        exit_code = int(suffix)
        require_int_field(
            path, line_number, event, record, "exitCode", expected=exit_code
        )
        return

    if event.startswith("entry:call:"):
        entry = event[len("entry:call:") :]
        if not entry:
            raise ValueError(f"{location} requires a non-empty entry name")
        require_string_match(path, line_number, event, record, "entry", entry)
        return

    if event == "entry:invalid:blocked":
        entry = record.get("entry")
        if not isinstance(entry, str) or not entry:
            raise ValueError(f"{location} requires entry to be a non-empty string")
        if record.get("fallbackBlocked") is not True:
            raise ValueError(
                f"{location} requires fallbackBlocked to be boolean true"
            )
        if record.get("coordinatorEmitted") is not False:
            raise ValueError(
                f"{location} requires coordinatorEmitted to be boolean false"
            )
        return

    if event.startswith("fallback:load:"):
        kind = event[len("fallback:load:") :]
        if not kind:
            raise ValueError(f"{location} requires a non-empty fallback kind")
        require_string_match(path, line_number, event, record, "fallback", kind)
        return

    raise ValueError(f"{location} is not a recognized event label")


def load_trace(path: Path) -> tuple[dict[str, Any], list[dict[str, Any]]]:
    parsed: list[tuple[int, dict[str, Any]]] = []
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
            parsed.append((line_number, record))

    if not parsed:
        raise ValueError(f"{path}: trace contains no records")

    first_line_number, first = parsed[0]
    if first[EVENT_KEY] != "begin":
        raise ValueError(
            f"{path}:{first_line_number}: first event must be 'begin'"
        )
    for key in REQUIRED_FIRST_KEYS:
        if key not in first:
            raise ValueError(
                f"{path}:{first_line_number}: first record is missing {key!r}"
            )
    if not isinstance(first["scenario"], str) or not first["scenario"]:
        raise ValueError(
            f"{path}:{first_line_number}: scenario must be a non-empty string"
        )
    if not isinstance(first["expectedStage"], str) or not first["expectedStage"]:
        raise ValueError(
            f"{path}:{first_line_number}: expectedStage must be a non-empty string"
        )
    if not is_int_not_bool(first["expectedExitCode"]):
        raise ValueError(
            f"{path}:{first_line_number}: expectedExitCode must be an integer"
        )
    if not isinstance(first["expectedDiagnostic"], str):
        raise ValueError(
            f"{path}:{first_line_number}: expectedDiagnostic must be a string"
        )

    module_symbols: dict[int, str] = {}
    for line_number, record in parsed[1:]:
        if record[EVENT_KEY] == "begin":
            raise ValueError(
                f"{path}:{line_number}: duplicate 'begin' event is not allowed"
            )
        for key in ("module", "action", "ordinal", "code", "exitCode"):
            if key in record and not isinstance(record[key], (int, str, bool)):
                raise ValueError(
                    f"{path}:{line_number}: field {key!r} must be a scalar"
                )
        validate_event(path, line_number, record)
        if record[EVENT_KEY].startswith("module:call:") and "symbol" in record:
            module_id = record["module"]
            symbol = record["symbol"]
            if module_id in module_symbols and module_symbols[module_id] != symbol:
                raise ValueError(
                    f"{path}:{line_number}: module {module_id} changed its "
                    "initializer symbol"
                )
            for other_module, other_symbol in module_symbols.items():
                if other_module != module_id and other_symbol == symbol:
                    raise ValueError(
                        f"{path}:{line_number}: initializer symbol is reused "
                        f"by modules {other_module} and {module_id}"
                    )
            module_symbols[module_id] = symbol

    records = [record for _, record in parsed]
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


def begin_record(
    scenario: str,
    expected_stage: str,
    expected_exit_code: int,
    expected_diagnostic: str = "",
) -> dict[str, Any]:
    return {
        "event": "begin",
        "scenario": scenario,
        "expectedStage": expected_stage,
        "expectedExitCode": expected_exit_code,
        "expectedDiagnostic": expected_diagnostic,
    }


def self_test() -> int:
    valid_cases: list[tuple[str, list[dict[str, Any]]]] = [
        (
            "valid-full",
            [
                begin_record("diamond", "complete", 0),
                {"event": "gate:import:pass"},
                {"event": "gate:init:pass"},
                {"event": "plan:verified"},
                {"event": "coordinator:emit", "coordinator": "zom.module_init"},
                {
                    "event": "module:call:1",
                    "module": 1,
                    "symbol": "zom.module.init.digest-1",
                },
                {
                    "event": "action:complete:2",
                    "action": 2,
                    "sourceOrdinal": 0,
                    "byteStart": 100,
                    "orderingKeyBytes": [129],
                },
                {"event": "module:complete:1", "module": 1},
                {"event": "entry:call:main", "entry": "main"},
            ],
        ),
        (
            "valid-object",
            [
                begin_record("const_only", "object_only", -1),
                {"event": "gate:import:pass"},
                {"event": "gate:init:pass"},
                {"event": "plan:verified"},
                {
                    "event": "object:no-coordinator",
                    "dynamicActions": 0,
                    "coordinatorEmitted": False,
                },
            ],
        ),
        (
            "valid-live-symbol",
            [
                begin_record("diamond", "complete", 0),
                {
                    "event": "module:call:1",
                    "module": 1,
                    "symbol": "zom.module.init." + "a" * 64,
                },
                {"event": "module:complete:1", "module": 1},
            ],
        ),
        (
            "valid-diagnostic",
            [
                begin_record("import_cycle", "import_rejected", -1, "ZOM3011"),
                {"event": "diagnostic:ZOM3011", "code": "ZOM3011"},
            ],
        ),
        (
            "valid-panic",
            [
                begin_record("panic_mid_dag", "panic_abort", 101),
                {"event": "panic:exit:101", "exitCode": 101},
            ],
        ),
        (
            "valid-return",
            [
                begin_record("init_only", "complete", 0),
                {"event": "coordinator:return:0", "exitCode": 0},
            ],
        ),
        (
            "valid-invalid-entry",
            [
                begin_record("invalid_named", "entry_blocked", -1),
                {
                    "event": "entry:invalid:blocked",
                    "entry": "main",
                    "fallbackBlocked": True,
                    "coordinatorEmitted": False,
                },
            ],
        ),
        (
            "valid-fallback",
            [
                begin_record("fallback_let", "complete", 0),
                {"event": "fallback:load:let", "fallback": "let"},
            ],
        ),
    ]
    invalid_cases: list[tuple[str, list[dict[str, Any]]]] = [
        (
            "module-call-module-mismatch",
            [
                begin_record("diamond", "complete", 0),
                {
                    "event": "module:call:1",
                    "module": 2,
                    "symbol": "zom.module.init.digest-1",
                },
            ],
        ),
        (
            "module-call-symbol-mismatch",
            [
                begin_record("diamond", "complete", 0),
                {
                    "event": "module:call:1",
                    "module": 1,
                    "symbol": "zom.module.init.digest-2",
                },
            ],
        ),
        (
            "module-complete-missing-module",
            [
                begin_record("diamond", "complete", 0),
                {"event": "module:complete:1"},
            ],
        ),
        (
            "action-complete-action-mismatch",
            [
                begin_record("diamond", "complete", 0),
                {"event": "action:complete:2", "action": 3},
            ],
        ),
        (
            "diagnostic-code-mismatch",
            [
                begin_record("import_cycle", "import_rejected", -1, "ZOM3011"),
                {"event": "diagnostic:ZOM3011", "code": "ZOM3014"},
            ],
        ),
        (
            "panic-exit-code-mismatch",
            [
                begin_record("panic_mid_dag", "panic_abort", 101),
                {"event": "panic:exit:101", "exitCode": 100},
            ],
        ),
        (
            "fallback-load-mismatch",
            [
                begin_record("fallback_let", "complete", 0),
                {"event": "fallback:load:let", "fallback": "mut"},
            ],
        ),
        (
            "entry-call-mismatch",
            [
                begin_record("diamond", "complete", 0),
                {"event": "entry:call:main", "entry": "other"},
            ],
        ),
        (
            "live-symbol-uppercase",
            [
                begin_record("diamond", "complete", 0),
                {
                    "event": "module:call:1",
                    "module": 1,
                    "symbol": "zom.module.init." + "A" * 64,
                },
            ],
        ),
        (
            "live-symbol-short",
            [
                begin_record("diamond", "complete", 0),
                {
                    "event": "module:call:1",
                    "module": 1,
                    "symbol": "zom.module.init." + "a" * 63,
                },
            ],
        ),
        (
            "live-symbol-reused",
            [
                begin_record("diamond", "complete", 0),
                {
                    "event": "module:call:1",
                    "module": 1,
                    "symbol": "zom.module.init." + "a" * 64,
                },
                {
                    "event": "module:call:2",
                    "module": 2,
                    "symbol": "zom.module.init." + "a" * 64,
                },
            ],
        ),
        (
            "module-symbol-changed",
            [
                begin_record("diamond", "complete", 0),
                {
                    "event": "module:call:1",
                    "module": 1,
                    "symbol": "zom.module.init." + "a" * 64,
                },
                {
                    "event": "module:call:1",
                    "module": 1,
                    "symbol": "zom.module.init." + "b" * 64,
                },
            ],
        ),
        (
            "duplicate-begin",
            [
                begin_record("diamond", "complete", 0),
                begin_record("diamond", "complete", 0),
            ],
        ),
        (
            "unknown-event-label",
            [
                begin_record("diamond", "complete", 0),
                {"event": "mystery:event"},
            ],
        ),
        (
            "malformed-module-suffix",
            [
                begin_record("diamond", "complete", 0),
                {"event": "module:call:x", "module": 1},
            ],
        ),
        (
            "bool-as-integer",
            [
                begin_record("diamond", "complete", 100),
                {"event": "panic:exit:101", "exitCode": True},
            ],
        ),
    ]

    failures = 0
    with tempfile.TemporaryDirectory(prefix="trace-to-tla-selftest-") as temp_root:
        root = Path(temp_root)
        for name, records in valid_cases:
            path = root / f"{name}.ndjson"
            path.write_text(
                "\n".join(json.dumps(record) for record in records) + "\n",
                encoding="utf-8",
                newline="\n",
            )
            try:
                render(path)
            except (OSError, ValueError) as error:
                print(
                    f"self-test failure: valid case {name} was rejected: {error}",
                    file=sys.stderr,
                )
                failures += 1
            else:
                print(f"self-test ok: valid case {name} accepted")

        for name, records in invalid_cases:
            path = root / f"{name}.ndjson"
            path.write_text(
                "\n".join(json.dumps(record) for record in records) + "\n",
                encoding="utf-8",
                newline="\n",
            )
            try:
                render(path)
            except ValueError as error:
                message = str(error)
                if str(path) not in message:
                    print(
                        f"self-test failure: negative case {name} error lacks "
                        f"path:line context: {message}",
                        file=sys.stderr,
                    )
                    failures += 1
                else:
                    print(f"self-test ok: negative case {name} rejected: {message}")
            except OSError as error:
                print(
                    f"self-test failure: negative case {name} raised OSError: {error}",
                    file=sys.stderr,
                )
                failures += 1
            else:
                print(
                    f"self-test failure: negative case {name} was accepted",
                    file=sys.stderr,
                )
                failures += 1

    if failures:
        print(f"self-test failed: {failures} case(s)", file=sys.stderr)
        return 1
    print(
        f"self-test passed: {len(valid_cases)} valid cases, "
        f"{len(invalid_cases)} negative cases"
    )
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", type=Path)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--self-test", action="store_true", dest="self_test")
    args = parser.parse_args()

    if args.self_test:
        if args.input is not None or args.output is not None:
            parser.error("--self-test cannot be combined with --input or --output")
        return self_test()

    if args.input is None or args.output is None:
        parser.error("--input and --output are required unless --self-test is given")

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
