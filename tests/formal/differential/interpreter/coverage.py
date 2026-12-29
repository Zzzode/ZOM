"""Anti-vacuity coverage contract validation for Stage 2b harnesses."""

from __future__ import annotations

from dataclasses import dataclass
from typing import Any

from .events import TraceEvents


class CoverageError(Exception):
    """Raised when a harness does not satisfy its declared coverage contract."""

    def __init__(self, failures: list[str]):
        super().__init__("; ".join(failures))
        self.failures = failures


REQUIRED_NONEMPTY_SETS = (
    "required_blocks",
    "required_edges",
    "required_opcodes",
    "required_projections",
    "required_calls",
    "required_statements",
    "required_rvalues",
    "required_terminators",
)


def validate_contract_shape(contract: Any) -> list[str]:
    errors: list[str] = []
    if not isinstance(contract, dict):
        return ["coverage contract must be an object"]
    min_steps = contract.get("min_steps")
    if not isinstance(min_steps, int) or isinstance(min_steps, bool) or min_steps <= 0:
        errors.append("coverage contract min_steps must be a positive integer")
    for key in REQUIRED_NONEMPTY_SETS:
        value = contract.get(key)
        if not isinstance(value, list) or not value:
            errors.append(f"coverage contract {key} must be a non-empty list")
            continue
        if any(not isinstance(item, str) or not item for item in value):
            errors.append(f"coverage contract {key} entries must be non-empty strings")
        if len(set(value)) != len(value):
            errors.append(f"coverage contract {key} contains duplicate entries")
    for key in ("required_panics",):
        if key in contract:
            value = contract.get(key)
            if not isinstance(value, list) or any(
                not isinstance(item, str) or not item for item in value
            ):
                errors.append(f"coverage contract {key} must be a list of strings")
    min_deinit = contract.get("min_deinitializations")
    if min_deinit is not None and (
        not isinstance(min_deinit, int) or isinstance(min_deinit, bool) or min_deinit < 0
    ):
        errors.append("coverage contract min_deinitializations must be a non-negative integer")
    return errors


def _set_errors(label: str, observed: set[str], required: Any) -> list[str]:
    if not isinstance(required, list):
        return [f"{label}: contract entry is not a list"]
    missing = sorted(item for item in required if item not in observed)
    if missing:
        return [f"{label}: missing required events {missing}"]
    return []


@dataclass
class CoverageResult:
    ok: bool
    failures: list[str]
    contract: dict[str, Any]
    observed: dict[str, Any]


def check_coverage(events: TraceEvents, contract: dict[str, Any]) -> CoverageResult:
    failures = validate_contract_shape(contract)
    snapshot = events.snapshot()
    if failures:
        return CoverageResult(False, failures, contract, snapshot)
    min_steps = contract["min_steps"]
    if events.steps < min_steps:
        failures.append(f"step count {events.steps} is below required minimum {min_steps}")
    if events.deinitialize_count < contract.get("min_deinitializations", 0):
        failures.append(
            f"deinitialization count {events.deinitialize_count} is below required minimum "
            f"{contract.get('min_deinitializations', 0)}"
        )
    checks = (
        ("blocks", events.blocks, "required_blocks"),
        ("edges", events.edges, "required_edges"),
        ("opcodes", events.opcodes, "required_opcodes"),
        ("projections", events.projections, "required_projections"),
        ("calls", events.calls, "required_calls"),
        ("statements", events.statements, "required_statements"),
        ("rvalues", events.rvalues, "required_rvalues"),
        ("terminators", events.terminators, "required_terminators"),
        ("panics", events.panics, "required_panics"),
    )
    for label, observed, key in checks:
        if key in contract or key in REQUIRED_NONEMPTY_SETS:
            failures.extend(_set_errors(label, observed, contract.get(key, [])))
    return CoverageResult(not failures, failures, contract, snapshot)
