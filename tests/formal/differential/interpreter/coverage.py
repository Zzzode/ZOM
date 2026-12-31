"""Anti-vacuity coverage contract validation for Stage 2b harnesses."""

from __future__ import annotations

from dataclasses import dataclass
from typing import Any, Optional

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


GLOBAL_COVERAGE_REQUIRED_KEYS = (
    "min_global_loads",
    "min_global_address_takes",
    "min_zero_sized_global_address_takes",
    "min_global_dependencies",
    "required_global_kinds",
)

GLOBAL_RVALUE_KINDS = ("global_load", "global_addr")
DYNAMIC_GLOBAL_COVERAGE_KEYS = (
    "min_initialization_actions",
    "min_global_stores",
    "required_runtime_operations",
)


@dataclass(frozen=True)
class GlobalUsage:
    """Global facts derived from a decoded Built MIR module."""

    global_count: int
    global_load_count: int
    global_address_count: int
    rvalue_kinds: tuple[str, ...]
    global_dependency_count: int = 0
    writable_global_count: int = 0
    dynamic_action_count: int = 0
    runtime_operation_count: int = 0
    runtime_operation_kinds: tuple[str, ...] = ()

    @property
    def has_globals(self) -> bool:
        return self.global_count > 0


def derive_global_usage(module: Any) -> GlobalUsage:
    """Derive global declarations and global rvalue kinds from decoded MIR."""

    declarations = list(getattr(module, "globals", None) or [])
    bodies = list(getattr(module, "functions", None) or [])
    for instance in getattr(module, "instances", None) or []:
        body = getattr(instance, "body", None)
        if body is not None:
            bodies.append(body)

    load_count = 0
    address_count = 0
    kinds: set[str] = set()
    for function in bodies:
        for block in getattr(function, "blocks", None) or []:
            for statement in getattr(block, "statements", None) or []:
                rvalue = getattr(statement, "rvalue", None)
                kind = getattr(rvalue, "kind", None)
                if kind == "global-load":
                    load_count += 1
                    kinds.add("global_load")
                elif kind == "global-addr":
                    address_count += 1
                    kinds.add("global_addr")
    dependency_count = sum(
        len(getattr(declaration, "dependencies", None) or ())
        for declaration in declarations
    )
    writable_count = sum(
        1
        for declaration in declarations
        if getattr(declaration, "mutability", None) == "mutable"
    )
    dynamic_action_count = 0
    runtime_operation_count = 0
    runtime_kinds: set[str] = set()
    for declaration in declarations:
        if (
            getattr(declaration, "mutability", None) == "mutable"
            and getattr(declaration, "runtime_initialized", False)
            and getattr(declaration, "constant", None) is None
        ):
            dynamic_action_count += 1
            operations = getattr(declaration, "runtime_operations", None) or ()
            runtime_operation_count += len(operations)
            for operation in operations:
                runtime_kinds.add(getattr(operation, "kind", ""))
    return GlobalUsage(
        global_count=len(declarations),
        global_load_count=load_count,
        global_address_count=address_count,
        rvalue_kinds=tuple(sorted(kinds)),
        global_dependency_count=dependency_count,
        writable_global_count=writable_count,
        dynamic_action_count=dynamic_action_count,
        runtime_operation_count=runtime_operation_count,
        runtime_operation_kinds=tuple(sorted(runtime_kinds)),
    )


def validate_contract_shape(
    contract: Any,
    requires_module_globals: bool = False,
    required_global_rvalues: Optional[set[str]] = None,
    global_usage: Optional[GlobalUsage] = None,
    events: Optional[TraceEvents] = None,
) -> list[str]:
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
    required_rvalues = contract.get("required_rvalues")
    schema_declares_globals = any(
        key in contract for key in GLOBAL_COVERAGE_REQUIRED_KEYS
    ) or (
        isinstance(required_rvalues, list)
        and any(item in ("global_load", "global_addr") for item in required_rvalues)
    )
    effective_requires_globals = requires_module_globals or schema_declares_globals
    if effective_requires_globals:
        for key in GLOBAL_COVERAGE_REQUIRED_KEYS:
            if key not in contract:
                errors.append(
                    f"coverage contract {key} is required for module global harnesses"
                )
        if required_global_rvalues is None:
            declared_global_rvalues = {
                kind
                for kind in GLOBAL_RVALUE_KINDS
                if isinstance(required_rvalues, list) and kind in required_rvalues
            }
            if not declared_global_rvalues:
                errors.append(
                    "coverage contract required_rvalues must include at least one "
                    "module global rvalue for module global harnesses"
                )
            required_global_rvalues = declared_global_rvalues
        if isinstance(required_rvalues, list) and required_rvalues:
            for required in sorted(required_global_rvalues):
                if required not in required_rvalues:
                    errors.append(
                        f"coverage contract required_rvalues must include {required} "
                        "for module global harnesses"
                    )
    for key in (
        "min_global_loads",
        "min_global_address_takes",
        "min_zero_sized_global_address_takes",
        "min_global_dependencies",
    ):
        if key in contract:
            value = contract.get(key)
            if value is None and effective_requires_globals:
                errors.append(f"coverage contract {key} must not be null")
            elif value is not None and (
                not isinstance(value, int) or isinstance(value, bool) or value < 0
            ):
                errors.append(f"coverage contract {key} must be a non-negative integer")
    if effective_requires_globals:
        # A declared minimum of zero is vacuous once the decoded MIR or the
        # observed trace proves the corresponding access actually occurs.
        positive_minima: list[tuple[str, int]] = []
        if global_usage is not None:
            if global_usage.global_load_count > 0:
                positive_minima.append(("min_global_loads", global_usage.global_load_count))
            if global_usage.global_address_count > 0:
                positive_minima.append(
                    ("min_global_address_takes", global_usage.global_address_count)
                )
            if global_usage.global_dependency_count > 0:
                positive_minima.append(
                    ("min_global_dependencies", global_usage.global_dependency_count)
                )
        if events is not None and events.zero_sized_global_address_count > 0:
            positive_minima.append(
                (
                    "min_zero_sized_global_address_takes",
                    events.zero_sized_global_address_count,
                )
            )
        for key, observed in positive_minima:
            value = contract.get(key) if isinstance(contract, dict) else None
            if not isinstance(value, int) or isinstance(value, bool) or value < 1:
                errors.append(
                    f"coverage contract {key} must be a positive integer (>= 1) "
                    f"because {observed} matching global access(es) were observed"
                )
    dynamic_trigger = (
        global_usage is not None and global_usage.dynamic_action_count > 0
    ) or (events is not None and events.initialization_action_count > 0)
    if dynamic_trigger:
        for key in DYNAMIC_GLOBAL_COVERAGE_KEYS:
            if key not in contract:
                errors.append(
                    f"coverage contract {key} is required for dynamic module global harnesses"
                )
        if global_usage is not None:
            required_ops = contract.get("required_runtime_operations")
            if isinstance(required_ops, list):
                for kind in sorted(set(global_usage.runtime_operation_kinds)):
                    if kind and kind not in required_ops:
                        errors.append(
                            "coverage contract required_runtime_operations must include "
                            f"{kind} for dynamic module global harnesses"
                        )
    for key in ("min_initialization_actions", "min_global_stores"):
        if key in contract:
            value = contract.get(key)
            if value is None and dynamic_trigger:
                errors.append(f"coverage contract {key} must not be null")
            elif value is not None and (
                not isinstance(value, int) or isinstance(value, bool) or value < 0
            ):
                errors.append(f"coverage contract {key} must be a non-negative integer")
    if "required_runtime_operations" in contract:
        runtime_ops = contract.get("required_runtime_operations")
        if runtime_ops is None and dynamic_trigger:
            errors.append("coverage contract required_runtime_operations must not be null")
        elif runtime_ops is not None:
            if not isinstance(runtime_ops, list) or not runtime_ops:
                errors.append(
                    "coverage contract required_runtime_operations must be a non-empty list"
                )
            elif any(not isinstance(item, str) or not item for item in runtime_ops):
                errors.append(
                    "coverage contract required_runtime_operations entries must be non-empty strings"
                )
            elif len(set(runtime_ops)) != len(runtime_ops):
                errors.append(
                    "coverage contract required_runtime_operations contains duplicate entries"
                )
    if dynamic_trigger:
        positive_dynamic: list[tuple[str, int]] = []
        if global_usage is not None and global_usage.dynamic_action_count > 0:
            positive_dynamic.append(
                ("min_initialization_actions", global_usage.dynamic_action_count)
            )
        if events is not None and events.initialization_action_count > 0:
            positive_dynamic.append(
                ("min_initialization_actions", events.initialization_action_count)
            )
        if events is not None and events.global_store_count > 0:
            positive_dynamic.append(("min_global_stores", events.global_store_count))
        seen_keys: set[str] = set()
        for key, observed in positive_dynamic:
            if key in seen_keys:
                continue
            seen_keys.add(key)
            value = contract.get(key) if isinstance(contract, dict) else None
            if not isinstance(value, int) or isinstance(value, bool) or value < 1:
                errors.append(
                    f"coverage contract {key} must be a positive integer (>= 1) "
                    f"because {observed} dynamic initialization event(s) were observed"
                )
    if "required_global_kinds" in contract:
        global_kinds = contract.get("required_global_kinds")
        if global_kinds is None and effective_requires_globals:
            errors.append("coverage contract required_global_kinds must not be null")
        elif global_kinds is not None:
            if not isinstance(global_kinds, list) or not global_kinds:
                errors.append("coverage contract required_global_kinds must be a non-empty list")
            elif any(not isinstance(item, str) or not item for item in global_kinds):
                errors.append(
                    "coverage contract required_global_kinds entries must be non-empty strings"
                )
            elif len(set(global_kinds)) != len(global_kinds):
                errors.append("coverage contract required_global_kinds contains duplicate entries")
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


def check_coverage(
    events: TraceEvents,
    contract: dict[str, Any],
    requires_module_globals: bool = False,
    global_usage: Optional[GlobalUsage] = None,
    manifest_declares_globals: Optional[bool] = None,
) -> CoverageResult:
    actual_requires_globals = (
        global_usage.has_globals if global_usage is not None else requires_module_globals
    )
    actual_global_rvalues = (
        set(global_usage.rvalue_kinds) if global_usage is not None else None
    )
    failures = validate_contract_shape(
        contract,
        requires_module_globals=actual_requires_globals,
        required_global_rvalues=actual_global_rvalues,
        global_usage=global_usage,
        events=events,
    )
    if global_usage is not None and manifest_declares_globals is not None:
        if global_usage.has_globals and not manifest_declares_globals:
            failures.append(
                "manifest module_globals is missing or false but Built MIR declares "
                f"{global_usage.global_count} module global(s)"
            )
        elif manifest_declares_globals and not global_usage.has_globals:
            failures.append(
                "manifest module_globals is true but Built MIR declares no module globals"
            )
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
    for key, observed, label in (
        ("min_global_loads", events.global_load_count, "global load count"),
        ("min_global_address_takes", events.global_address_count, "global address-take count"),
        (
            "min_zero_sized_global_address_takes",
            events.zero_sized_global_address_count,
            "zero-sized global address-take count",
        ),
        (
            "min_global_dependencies",
            events.global_dependency_count,
            "global dependency count",
        ),
        (
            "min_initialization_actions",
            events.initialization_action_count,
            "initialization action count",
        ),
        (
            "min_global_stores",
            events.global_store_count,
            "global store count",
        ),
    ):
        required = contract.get(key, 0)
        if observed < required:
            failures.append(f"{label} {observed} is below required minimum {required}")
    if "required_global_kinds" in contract:
        failures.extend(
            _set_errors("global kinds", events.global_kinds, contract.get("required_global_kinds"))
        )
    if "required_runtime_operations" in contract:
        failures.extend(
            _set_errors(
                "runtime operations",
                events.runtime_operations,
                contract.get("required_runtime_operations"),
            )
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
