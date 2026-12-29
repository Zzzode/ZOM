"""Manifest and checked-in fuzz bundle contract validation for Stage 2c."""

from __future__ import annotations

import json
from pathlib import Path
import re
import sys
from typing import Any, Optional

_FUZZ_DIR = Path(__file__).resolve().parent
_DIFF_DIR = _FUZZ_DIR.parent
for _path in (str(_DIFF_DIR), str(_FUZZ_DIR)):
    if _path not in sys.path:
        sys.path.insert(0, _path)

import generator  # noqa: E402
from interpreter import coverage  # noqa: E402
import minimize  # noqa: E402

FORBIDDEN_KEYS = {
    "version",
    "schema_version",
    "schemaVersion",
    "release_version",
    "releaseVersion",
    "format_version",
    "protocol_version",
    "timestamp",
    "created_at",
    "updated_at",
    "path",
    "paths",
    "commit",
    "commit_sha",
    "head",
    "revision",
}
MIR_MUTATION_FIELDS = {
    "arithmetic.op",
    "comparison.op",
    "arithmetic.left.constant.magnitude",
    "arithmetic.right.constant.magnitude",
    "use.operand.constant.magnitude",
    "destination.projections[0].positional_index",
    "destination.projections[1].positional_index",
    "use.operand.place.projections[0].positional_index",
    "use.operand.place.projections[1].positional_index",
    "terminator.switch.arms[0].target",
    "terminator.switch.arms[1].target",
    "terminator.switch.default_target",
    "terminator.goto.target",
}
PANIC_STDERR_PATTERN = re.compile(
    r"^zom: panic: forced-unwrap: main\.zom:[0-9]+:[0-9]+: "
    r"residual = <panic payload unavailable>\n$"
)
REQUIRED_BOUNDS = {
    "max_steps": 10000,
    "max_stack_depth": 64,
    "max_allocations": 1024,
    "max_output_bytes": 4096,
}
BUNDLE_BOUND_KEYS = set(REQUIRED_BOUNDS) | {
    "compile_timeout_seconds",
    "run_timeout_seconds",
    "wall_budget_tier0_seconds",
    "wall_budget_tier1_seconds",
}
MIN_SEEDS = 128
TIER0_SMOKE_SEEDS = 4


def _fail(errors: list[str], message: str) -> None:
    errors.append(message)


def _canonical(data: Any) -> str:
    return json.dumps(data, indent=2, sort_keys=True, ensure_ascii=True) + "\n"


def _load_ascii_json(
    path: Path, errors: list[str], label: str, require_canonical: bool = False
) -> Optional[Any]:
    try:
        raw = path.read_bytes()
    except OSError as error:
        _fail(errors, f"{label}: cannot read: {error}")
        return None
    try:
        text = raw.decode("ascii")
    except UnicodeDecodeError:
        _fail(errors, f"{label}: is not ASCII")
        return None
    try:
        data = json.loads(text)
    except json.JSONDecodeError as error:
        _fail(errors, f"{label}: invalid JSON: {error}")
        return None
    if require_canonical and _canonical(data) != text:
        _fail(errors, f"{label}: is not canonical sorted two-space ASCII JSON")
    return data


def _check_manifest_generic(data: dict[str, Any], text: str, errors: list[str]) -> None:
    if _canonical(data) != text:
        _fail(errors, "manifest is not canonical deterministic JSON")
    if data.get("contract") != "zom-assurance-manifest":
        _fail(errors, "unexpected manifest contract identifier")
    if data.get("manifest") != "zom-formal-assurance-manifest":
        _fail(errors, "unexpected manifest identifier")

    def check_separators(value: Any, top_key: Optional[str]) -> None:
        if isinstance(value, dict):
            for child_key, child in value.items():
                if "/" in child_key or "\\" in child_key:
                    _fail(errors, "manifest contains a path separator in a key")
                check_separators(child, child_key if top_key is None else top_key)
        elif isinstance(value, list):
            for child in value:
                check_separators(child, top_key)
        elif isinstance(value, str):
            if "\\" in value or (top_key != "specifications" and "/" in value):
                _fail(errors, "manifest contains a path separator")

    check_separators(data, None)
    if re.search(r"\d{4}-\d{2}-\d{2}", text):
        _fail(errors, "manifest contains an ISO timestamp")
    if re.search(r"(?i)(?<![A-Za-z0-9_.-])v[0-9]+\b(?!\.[0-9])", text):
        _fail(errors, "manifest contains an internal version token")
    if re.search(r"\b[A-Za-z0-9_]*V[0-9]+\b", text):
        _fail(errors, "manifest contains an API generation token")
    if re.search(r"\b[0-9a-f]{40}\b", text):
        _fail(errors, "manifest contains a 40-hex commit SHA")

    def walk(value: Any, key: Optional[str]) -> None:
        if isinstance(value, dict):
            for child_key, child in value.items():
                if child_key.lower() in FORBIDDEN_KEYS:
                    _fail(errors, f"manifest contains forbidden key {child_key}")
                walk(child, child_key)
        elif isinstance(value, list):
            for child in value:
                walk(child, key)
        elif isinstance(value, str):
            if key != "sha256" and re.fullmatch(r"[0-9a-f]{64}", value):
                _fail(errors, f"unexpected 64-hex value under key {key}")

    walk(data, None)
    layer = data.get("layer", "")
    if not isinstance(layer, str) or not all(
        token in layer for token in ("Layer 1", "Layer 2", "Layer 3a", "Layer 3b")
    ):
        _fail(errors, "top-level layer must include Layer 1, Layer 2, Layer 3a, and Layer 3b")
    scope = data.get("scope", "")
    if not isinstance(scope, str) or not all(
        token in scope for token in ("Stage 2b", "Stage 2c", "Layer 3b")
    ):
        _fail(errors, "top-level scope must describe Stage 2b and Stage 2c Layer 3b")
    deferred = data.get("deferred_components", [])
    if not isinstance(deferred, list):
        _fail(errors, "deferred_components must be a list")
        deferred = []
    stage2c = [
        item
        for item in deferred
        if isinstance(item, dict)
        and item.get("stage") == "Stage 2c"
        and "fuzzing" in str(item.get("component", "")).lower()
    ]
    if not stage2c:
        _fail(errors, "deferred_components missing Stage 2c fuzzing status entry")
    elif not any(item.get("status") == "active" for item in stage2c):
        _fail(errors, "Stage 2c entry must be marked active rather than deferred")
    open_boundary = [
        item for item in deferred if isinstance(item, dict) and item.get("status") == "OPEN"
    ]
    if not open_boundary:
        _fail(errors, "deferred_components missing explicit OPEN boundary entry")
    else:
        open_text = " ".join(
            str(item.get("component", "")) + " " + str(item.get("reason", ""))
            for item in open_boundary
        )
        for token in ("deinit", "RFC 0070", "signed integer overflow"):
            if token not in open_text:
                _fail(errors, f"OPEN boundary entry must state {token}")
    differential_tool = data.get("tools", {}).get("differential", {})
    if isinstance(differential_tool, dict):
        open_items = differential_tool.get("open_items", [])
        if not isinstance(open_items, list) or not open_items:
            _fail(errors, "tools.differential open_items must be non-empty")
        else:
            open_text = " ".join(str(item) for item in open_items)
            for token in ("signed integer overflow", "deinit", "RFC 0070", "Stage 2c"):
                if token not in open_text:
                    _fail(errors, f"tools.differential open_items must mention {token}")


def _check_coverage_contracts(
    script_dir: Path, manifest_contracts: list[str], catalog_contracts: set[str], errors: list[str]
) -> None:
    contract_dir = script_dir / "coverage-contracts"
    if not contract_dir.is_dir():
        _fail(errors, "coverage-contracts directory is missing")
        return
    actual = sorted(path.name for path in contract_dir.glob("*.json"))
    if sorted(manifest_contracts) != actual:
        _fail(errors, "manifest coverage contracts do not match coverage-contracts files")
    if not catalog_contracts.issubset(set(actual)):
        _fail(errors, "seed catalog references a missing coverage contract")
    for name in actual:
        data = _load_ascii_json(
            contract_dir / name, errors, f"coverage contract {name}", require_canonical=True
        )
        if not isinstance(data, dict):
            _fail(errors, f"coverage contract {name} must be an object")
            continue
        shape_errors = coverage.validate_contract_shape(data)
        for error in shape_errors:
            _fail(errors, f"coverage contract {name}: {error}")
        statements = data.get("required_statements", [])
        if "borrow" not in statements or "deinitialize" not in statements:
            _fail(errors, f"coverage contract {name} must require borrow and deinitialize")
        if data.get("min_deinitializations", 0) < 1:
            _fail(errors, f"coverage contract {name} must require at least one deinitialization")
        profile = name[:-5]
        if profile in generator.PROFILES:
            expected_panics = ["forced-unwrap"] if profile in generator.PANIC_PROFILES else []
            if data.get("required_panics", []) != expected_panics:
                _fail(errors, f"coverage contract {name}: required_panics must be {expected_panics}")


def _check_seed_catalog(
    script_dir: Path,
    bundle: dict[str, Any],
    coverage_names: list[str],
    errors: list[str],
) -> list[dict[str, Any]]:
    catalog_name = bundle.get("seed_catalog")
    if catalog_name != "seed-catalog.json":
        _fail(errors, "fuzz bundle seed_catalog must be seed-catalog.json")
        return []
    catalog_path = script_dir / catalog_name
    data = _load_ascii_json(catalog_path, errors, "seed catalog", require_canonical=True)
    if not isinstance(data, dict):
        return []
    text = catalog_path.read_bytes().decode("ascii")
    if re.search(r"\d{4}-\d{2}-\d{2}", text):
        _fail(errors, "seed catalog contains an ISO timestamp")
    if re.search(r"\b[0-9a-f]{40}\b", text):
        _fail(errors, "seed catalog contains a 40-hex value")
    if data.get("contract") != "zom-differential-fuzz-seed-catalog":
        _fail(errors, "seed catalog contract identifier is invalid")
    profiles = data.get("profiles")
    if profiles != list(generator.PROFILES):
        _fail(errors, "seed catalog profiles do not match generator profiles")
    entries = data.get("entries")
    if not isinstance(entries, list):
        _fail(errors, "seed catalog entries must be a list")
        return []
    if data.get("seed_count") != len(entries) or len(entries) < MIN_SEEDS:
        _fail(errors, f"seed catalog must contain at least {MIN_SEEDS} entries")
    if bundle.get("seed_count") != len(entries):
        _fail(errors, "fuzz bundle seed_count does not match seed catalog")
    seen_seeds: set[int] = set()
    tier0_entries = 0
    contract_set = set(coverage_names)
    for entry in entries:
        if not isinstance(entry, dict):
            _fail(errors, "seed catalog entry must be an object")
            continue
        seed = entry.get("seed")
        if not isinstance(seed, int) or isinstance(seed, bool) or seed <= 0:
            _fail(errors, f"seed catalog entry has invalid seed: {seed}")
            continue
        if seed in seen_seeds:
            _fail(errors, f"duplicate seed in catalog: {seed}")
        seen_seeds.add(seed)
        profile = entry.get("profile")
        if profile not in generator.PROFILES:
            _fail(errors, f"seed {seed} has unknown profile: {profile}")
            continue
        if profile != generator.profile_for_seed(seed):
            _fail(errors, f"seed {seed} profile does not match deterministic seed schedule")
        if entry.get("expected_mode") != generator.expected_mode_for(profile):
            _fail(errors, f"seed {seed} expected_mode does not match profile")
        if entry.get("feature_tags") != generator.feature_tags_for(profile):
            _fail(errors, f"seed {seed} feature_tags do not match profile")
        contract = entry.get("coverage_contract")
        expected_contract = generator.coverage_contract_for(profile)
        if contract != expected_contract:
            _fail(
                errors,
                f"seed {seed} coverage_contract must equal {expected_contract}: {contract}",
            )
        elif contract not in contract_set:
            _fail(errors, f"seed {seed} coverage contract is missing: {contract}")
        tiers = entry.get("tiers")
        if (
            not isinstance(tiers, list)
            or not tiers
            or any(tier not in ("tier0", "tier1") for tier in tiers)
        ):
            _fail(errors, f"seed {seed} has invalid tiers")
            tiers = []
        if "tier0" in tiers:
            tier0_entries += 1
        bounds = entry.get("bounds")
        if not isinstance(bounds, dict):
            _fail(errors, f"seed {seed} bounds missing")
        else:
            bundle_bounds = bundle.get("bounds", {})
            if not isinstance(bundle_bounds, dict):
                bundle_bounds = {}
            for key, expected in REQUIRED_BOUNDS.items():
                if bounds.get(key) != expected:
                    _fail(errors, f"seed {seed} bounds {key} must be {expected}")
            for key in ("compile_timeout_seconds", "run_timeout_seconds"):
                value = bounds.get(key)
                if not isinstance(value, int) or isinstance(value, bool) or value <= 0:
                    _fail(errors, f"seed {seed} bounds {key} must be positive")
                elif bundle_bounds.get(key) != value:
                    _fail(errors, f"seed {seed} bounds {key} must match fuzz bundle bounds")
        max_lines = entry.get("max_lines")
        max_functions = entry.get("max_functions")
        if not isinstance(max_lines, int) or isinstance(max_lines, bool) or max_lines <= 0:
            _fail(errors, f"seed {seed} max_lines is invalid")
            continue
        if (
            not isinstance(max_functions, int)
            or isinstance(max_functions, bool)
            or max_functions <= 0
        ):
            _fail(errors, f"seed {seed} max_functions is invalid")
            continue
        if "tier0" in tiers and (max_lines > 60 or max_functions > 10):
            _fail(errors, f"seed {seed} tier0 smoke limits must be at most 60 lines and 10 functions")
        try:
            program = generator.generate_program(seed, profile, limited="tier0" in tiers)
            source = generator.render_program(program)
            check_source = generator.generate_source(seed, profile, limited="tier0" in tiers)
        except Exception as error:
            _fail(errors, f"seed {seed} generator failed: {error}")
            continue
        if source != check_source:
            _fail(errors, f"seed {seed} generator is not deterministic")
        lines = generator.line_count(source)
        functions = generator.function_count(source)
        if lines > max_lines:
            _fail(errors, f"seed {seed} source has {lines} lines above {max_lines}")
        if functions > max_functions:
            _fail(errors, f"seed {seed} source has {functions} functions above {max_functions}")
        try:
            source.encode("ascii")
        except UnicodeEncodeError:
            _fail(errors, f"seed {seed} source is not ASCII")
    if tier0_entries != TIER0_SMOKE_SEEDS:
        _fail(errors, f"seed catalog must tag exactly {TIER0_SMOKE_SEEDS} tier0 smoke seeds")
    if bundle.get("tier0_smoke_seeds") != TIER0_SMOKE_SEEDS:
        _fail(errors, "fuzz bundle tier0_smoke_seeds must be four")
    return entries


def _validate_mutation_spec(
    spec: Any,
    name: str,
    mutation_ids: set[str],
    catalog_seeds: set[int],
    regression_ids: set[str],
    errors: list[str],
) -> Optional[dict[str, Any]]:
    if not isinstance(spec, dict):
        _fail(errors, f"mutation {name} must be an object")
        return None
    mid = spec.get("id")
    if not isinstance(mid, str) or not re.fullmatch(r"fuzz-mutation-[a-z0-9-]+", mid):
        _fail(errors, f"mutation {name} has invalid id: {mid}")
        return None
    for field in ("id", "kind", "fault_class", "summary"):
        if not isinstance(spec.get(field), str) or not spec.get(field):
            _fail(errors, f"mutation {mid} missing {field}")
    if spec.get("expect_kill") is not True:
        _fail(errors, f"mutation {mid} expect_kill must be true")
    target = spec.get("target")
    if not isinstance(target, dict):
        _fail(errors, f"mutation {mid} target must be an object")
    else:
        kind = target.get("kind")
        if kind == "seed":
            seed = target.get("seed")
            if not isinstance(seed, int) or isinstance(seed, bool) or seed not in catalog_seeds:
                _fail(errors, f"mutation {mid} targets unknown seed: {seed}")
        elif kind == "regression":
            rid = target.get("id")
            if rid not in regression_ids:
                _fail(errors, f"mutation {mid} targets unknown regression: {rid}")
        else:
            _fail(errors, f"mutation {mid} has invalid target kind: {kind}")
    kind = spec.get("kind")
    if kind not in ("mir", "interpreter"):
        _fail(errors, f"mutation {mid} kind must be mir or interpreter")
    elif kind == "interpreter":
        if spec.get("hook") not in minimize.META_HOOKS:
            _fail(errors, f"mutation {mid} has unknown interpreter hook: {spec.get('hook')}")
    else:
        selector = spec.get("selector")
        replacement = spec.get("replacement")
        if not isinstance(selector, dict):
            _fail(errors, f"mutation {mid} selector must be an object")
        else:
            if not isinstance(selector.get("function"), str) or not selector.get("function"):
                _fail(errors, f"mutation {mid} selector function is invalid")
            block = selector.get("block")
            if not isinstance(block, int) or isinstance(block, bool) or block <= 0:
                _fail(errors, f"mutation {mid} selector block is invalid")
            if selector.get("terminator") is not True:
                statement = selector.get("statement")
                if (
                    not isinstance(statement, int)
                    or isinstance(statement, bool)
                    or statement < 0
                ):
                    _fail(errors, f"mutation {mid} selector statement is invalid")
            if selector.get("field") not in MIR_MUTATION_FIELDS:
                _fail(errors, f"mutation {mid} selector field is unsupported")
        if not isinstance(replacement, dict) or len(replacement) != 1:
            _fail(errors, f"mutation {mid} replacement must contain one operation")
        else:
            key, value = next(iter(replacement.items()))
            if key == "byte":
                if not isinstance(value, int) or isinstance(value, bool) or not 0 <= value <= 255:
                    _fail(errors, f"mutation {mid} byte replacement is invalid")
            elif key == "uint32":
                if (
                    not isinstance(value, int)
                    or isinstance(value, bool)
                    or not 1 <= value <= 0xFFFFFFFF
                ):
                    _fail(errors, f"mutation {mid} uint32 replacement is invalid")
            elif key == "integer":
                if not isinstance(value, int) or isinstance(value, bool) or value < 0:
                    _fail(errors, f"mutation {mid} integer replacement is invalid")
            else:
                _fail(errors, f"mutation {mid} unknown replacement operation: {key}")
    return spec


def _check_mutations(
    script_dir: Path,
    bundle: dict[str, Any],
    catalog_seeds: set[int],
    regression_ids: set[str],
    errors: list[str],
) -> list[dict[str, Any]]:
    mutation_dir = script_dir / "mutations"
    if not mutation_dir.is_dir():
        _fail(errors, "mutations directory is missing")
        return []
    actual = sorted(path.name for path in mutation_dir.glob("*.json"))
    manifest_list = bundle.get("mutations", [])
    if not isinstance(manifest_list, list) or sorted(manifest_list) != actual:
        _fail(errors, "manifest mutations do not match mutations files")
    specs: list[dict[str, Any]] = []
    ids: set[str] = set()
    for name in actual:
        spec = _load_ascii_json(
            mutation_dir / name, errors, f"mutation {name}", require_canonical=True
        )
        validated = _validate_mutation_spec(
            spec, name, ids, catalog_seeds, regression_ids, errors
        )
        if validated is not None:
            if validated["id"] in ids:
                _fail(errors, f"duplicate mutation id: {validated['id']}")
            if name != f"{validated['id']}.json":
                _fail(errors, f"mutation {name} filename does not match id {validated['id']}")
            ids.add(validated["id"])
            specs.append(validated)
    interpreter_hooks = {
        spec.get("hook") for spec in specs if spec.get("kind") == "interpreter"
    }
    for required in ("mul-as-add", "comparison-invert"):
        if required not in interpreter_hooks:
            _fail(errors, f"mutation suite must include isolated interpreter hook {required}")
    if len(specs) < 4:
        _fail(errors, "mutation suite must contain at least four mutations")
    if sum(1 for spec in specs if spec.get("kind") == "mir") < 2:
        _fail(errors, "mutation suite must contain at least two MIR mutations")
    if sum(1 for spec in specs if spec.get("kind") == "interpreter") < 2:
        _fail(errors, "mutation suite must contain at least two interpreter meta mutations")
    if len({spec.get("fault_class") for spec in specs}) < 2:
        _fail(errors, "mutation suite must cover at least two fault classes")
    return specs


def _check_regressions(
    script_dir: Path,
    bundle: dict[str, Any],
    coverage_names: list[str],
    mutation_specs: list[dict[str, Any]],
    catalog_seeds: set[int],
    errors: list[str],
) -> list[dict[str, Any]]:
    regression_dir = script_dir / "regression"
    if not regression_dir.is_dir():
        _fail(errors, "regression directory is missing")
        return []
    metadata_files = sorted(path.name for path in regression_dir.glob("*.json"))
    manifest_list = bundle.get("regressions", [])
    if not isinstance(manifest_list, list) or sorted(manifest_list) != metadata_files:
        _fail(errors, "manifest regressions do not match regression metadata files")
    if len(metadata_files) < 2:
        _fail(errors, "at least two minimized regression samples are required")
    mutation_by_id = {spec["id"]: spec for spec in mutation_specs}
    records: list[dict[str, Any]] = []
    for name in metadata_files:
        data = _load_ascii_json(
            regression_dir / name, errors, f"regression {name}", require_canonical=True
        )
        if not isinstance(data, dict):
            continue
        rid = data.get("id")
        if not isinstance(rid, str) or not re.fullmatch(r"regression-[a-z0-9-]+", rid):
            _fail(errors, f"regression {name} has invalid id: {rid}")
            continue
        source_name = data.get("source")
        if not isinstance(source_name, str) or not source_name.endswith(".zom"):
            _fail(errors, f"regression {rid} has invalid source filename")
            continue
        source_path = regression_dir / source_name
        if not source_path.is_file():
            _fail(errors, f"regression {rid} source file missing: {source_name}")
            continue
        try:
            source_text = source_path.read_bytes().decode("ascii")
        except UnicodeDecodeError:
            _fail(errors, f"regression {rid} source is not ASCII")
            continue
        if name != f"{rid}.json":
            _fail(errors, f"regression {rid} metadata filename does not match id")
        for field in ("feature_tags",):
            value = data.get(field)
            if not isinstance(value, list) or not value or any(
                not isinstance(item, str) or not item for item in value
            ):
                _fail(errors, f"regression {rid} missing {field}")
        mode = data.get("expected_mode")
        exit_code = data.get("exit_code")
        stdout = data.get("stdout")
        stderr = data.get("stderr")
        if mode not in ("normal", "panic-forced-unwrap"):
            _fail(errors, f"regression {rid} has invalid expected_mode")
        if not isinstance(exit_code, int) or isinstance(exit_code, bool):
            _fail(errors, f"regression {rid} exit_code must be an integer")
        if not isinstance(stdout, str) or not isinstance(stderr, str):
            _fail(errors, f"regression {rid} stdout and stderr must be strings")
        elif mode == "normal":
            if not (0 <= exit_code <= 125) or exit_code == 101:
                _fail(errors, f"regression {rid} normal exit_code is invalid")
            if stdout != "" or stderr != "":
                _fail(errors, f"regression {rid} normal stdout and stderr must be empty")
        elif mode == "panic-forced-unwrap":
            if exit_code != 101:
                _fail(errors, f"regression {rid} panic exit_code must be 101")
            if stdout != "" or PANIC_STDERR_PATTERN.fullmatch(stderr) is None:
                _fail(errors, f"regression {rid} panic output contract is invalid")
        contract = data.get("coverage_contract")
        if contract not in set(coverage_names):
            _fail(errors, f"regression {rid} coverage contract is missing: {contract}")
        source_lines = len(source_text.splitlines())
        lines = data.get("lines")
        if not isinstance(lines, int) or isinstance(lines, bool) or lines != source_lines:
            _fail(errors, f"regression {rid} lines does not match source line count")
        before_lines = data.get("before_lines")
        after_lines = data.get("after_lines")
        if before_lines is not None or after_lines is not None:
            if (
                not isinstance(before_lines, int)
                or isinstance(before_lines, bool)
                or not isinstance(after_lines, int)
                or isinstance(after_lines, bool)
                or before_lines <= 0
                or after_lines <= 0
                or after_lines > before_lines
                or after_lines != source_lines
            ):
                _fail(errors, f"regression {rid} minimization line metadata is invalid")
        seed = data.get("minimized_from_seed")
        if seed is not None and (not isinstance(seed, int) or isinstance(seed, bool) or seed not in catalog_seeds):
            _fail(errors, f"regression {rid} minimized_from_seed is invalid")
        mutation_id = data.get("mutation")
        if mutation_id is not None:
            if mutation_id not in mutation_by_id:
                _fail(errors, f"regression {rid} references unknown mutation {mutation_id}")
        signature = data.get("signature")
        if signature is not None:
            if not isinstance(signature, dict) or set(signature.keys()) != {
                "baseline_mode",
                "mutant_mode",
                "diff_fields",
            }:
                _fail(errors, f"regression {rid} signature metadata is invalid")
        records.append(data)
    has_mul_regression = False
    for record in records:
        mutation_id = record.get("mutation")
        if mutation_id in mutation_by_id:
            mutation = mutation_by_id[mutation_id]
            if mutation.get("kind") == "interpreter" and mutation.get("hook") == "mul-as-add":
                has_mul_regression = True
    if not has_mul_regression:
        _fail(errors, "regression corpus must include the minimized mul-as-add counterexample")
    if not any(
        "ownership" in " ".join(record.get("feature_tags", []))
        and "control" in " ".join(record.get("feature_tags", []))
        for record in records
    ):
        _fail(errors, "regression corpus must include an ownership and control-flow sample")
    return records


def _check_admission(
    script_dir: Path, bundle: dict[str, Any], errors: list[str]
) -> None:
    admission = bundle.get("alive2_admission")
    if not isinstance(admission, dict):
        _fail(errors, "fuzz bundle alive2_admission is missing")
        return
    if set(admission.keys()) != {"tier0", "tier1"}:
        _fail(errors, "alive2_admission must declare tier0 and tier1")
        return
    timeouts: dict[str, tuple[int, int]] = {}
    for tier in ("tier0", "tier1"):
        config = admission.get(tier)
        if not isinstance(config, dict):
            _fail(errors, f"alive2_admission {tier} must be an object")
            continue
        source = config.get("source")
        if not isinstance(source, str) or not source.endswith(".zom"):
            _fail(errors, f"alive2_admission {tier} source is invalid")
        else:
            source_path = script_dir / "admission" / source
            if not source_path.is_file():
                _fail(errors, f"alive2_admission {tier} source file missing: {source}")
            else:
                try:
                    source_path.read_bytes().decode("ascii")
                except UnicodeDecodeError:
                    _fail(errors, f"alive2_admission {tier} source is not ASCII")
        if config.get("target_triple") != "x86_64-unknown-linux-gnu":
            _fail(errors, f"alive2_admission {tier} target triple is invalid")
        if config.get("opt_levels") != ["-O0", "-O2"]:
            _fail(errors, f"alive2_admission {tier} opt levels are invalid")
        entries = config.get("entries")
        if not isinstance(entries, list) or not entries:
            _fail(errors, f"alive2_admission {tier} entries must be non-empty")
            entries = []
        functions: list[str] = []
        for entry in entries:
            if not isinstance(entry, dict):
                _fail(errors, f"alive2_admission {tier} entry must be an object")
                continue
            function = entry.get("function")
            if not isinstance(function, str) or not re.fullmatch(
                r"zom\.function\.[0-9]+", function
            ):
                _fail(errors, f"alive2_admission {tier} invalid function: {function}")
                continue
            if function in functions:
                _fail(errors, f"alive2_admission {tier} duplicate function: {function}")
            functions.append(function)
            if not isinstance(entry.get("source"), str) or not entry.get("source"):
                _fail(errors, f"alive2_admission {tier} entry {function} missing source")
        excluded = config.get("excluded_functions")
        if not isinstance(excluded, list) or not excluded:
            _fail(errors, f"alive2_admission {tier} must declare excluded_functions")
            excluded = []
        for function in excluded:
            if not isinstance(function, str) or not re.fullmatch(
                r"zom\.function\.[0-9]+", function
            ):
                _fail(errors, f"alive2_admission {tier} invalid excluded function: {function}")
            elif function in functions:
                _fail(errors, f"alive2_admission {tier} excluded function overlaps entries")
        if len(set(excluded)) != len(excluded):
            _fail(errors, f"alive2_admission {tier} duplicate excluded functions")
        probe = config.get("excluded_probe")
        if not isinstance(probe, dict) or set(probe.keys()) != {
            "function",
            "source",
            "reason",
        }:
            _fail(
                errors,
                f"alive2_admission {tier} must declare excluded_probe with function, source, reason",
            )
        else:
            probe_function = probe.get("function")
            probe_source = probe.get("source")
            probe_reason = probe.get("reason")
            if probe_function not in excluded:
                _fail(
                    errors,
                    f"alive2_admission {tier} excluded_probe function must be an excluded function",
                )
            if probe_source != "excluded_probe":
                _fail(
                    errors,
                    f"alive2_admission {tier} excluded_probe source must be excluded_probe",
                )
            if (
                not isinstance(probe_reason, str)
                or "excluded_probe" not in probe_reason
                or "negative control" not in probe_reason.lower()
            ):
                _fail(
                    errors,
                    f"alive2_admission {tier} excluded_probe reason must explain the intentional negative control",
                )
        allow = config.get("tcb_allowlist")
        if not isinstance(allow, dict) or set(allow.keys()) != {
            "intrinsic_prefixes",
            "runtime_symbols",
        }:
            _fail(errors, f"alive2_admission {tier} tcb_allowlist is invalid")
        else:
            prefixes = allow.get("intrinsic_prefixes")
            symbols = allow.get("runtime_symbols")
            if prefixes != ["llvm."]:
                _fail(errors, f"alive2_admission {tier} intrinsic prefixes must be exactly llvm.")
            if symbols != ["__zom_panic"]:
                _fail(errors, f"alive2_admission {tier} runtime symbols must be exactly __zom_panic")
        for field in (
            "max_function_lines",
            "max_function_instructions",
            "smt_timeout_ms",
            "process_timeout_seconds",
        ):
            value = config.get(field)
            if not isinstance(value, int) or isinstance(value, bool) or value <= 0:
                _fail(errors, f"alive2_admission {tier} {field} must be a positive integer")
        timeouts[tier] = (
            config.get("smt_timeout_ms", 0),
            config.get("process_timeout_seconds", 0),
        )
    if "tier0" in timeouts and "tier1" in timeouts:
        if timeouts["tier0"][0] >= timeouts["tier1"][0]:
            _fail(errors, "alive2_admission tier1 smt timeout must exceed tier0")
        if timeouts["tier0"][1] > timeouts["tier1"][1]:
            _fail(errors, "alive2_admission tier1 process timeout must not be smaller")


def verify_manifest(script_dir: Path, repo_root: Path) -> int:
    errors: list[str] = []
    manifest_path = repo_root / "tests" / "formal" / "assurance-manifest.json"
    if not manifest_path.is_file():
        print(f"formal-differential-fuzzing: manifest missing: {manifest_path}", file=sys.stderr)
        return 2
    try:
        raw = manifest_path.read_bytes()
        text = raw.decode("ascii")
    except (OSError, UnicodeDecodeError) as error:
        print(f"manifest contract FAIL: cannot read ASCII manifest: {error}", file=sys.stderr)
        return 2
    try:
        data = json.loads(text)
    except json.JSONDecodeError as error:
        print(f"manifest contract FAIL: invalid JSON: {error}", file=sys.stderr)
        return 2
    if not isinstance(data, dict):
        print("manifest contract FAIL: top level must be an object", file=sys.stderr)
        return 2
    _check_manifest_generic(data, text, errors)
    bundles = data.get("fuzz_bundles")
    if not isinstance(bundles, list) or not bundles:
        _fail(errors, "manifest lacks fuzz_bundles")
        bundle: dict[str, Any] = {}
    else:
        bundle = bundles[0]
        if len(bundles) != 1:
            _fail(errors, "manifest must declare exactly one fuzz bundle")
        if not isinstance(bundle, dict):
            _fail(errors, "fuzz bundle must be an object")
            bundle = {}
        for field, expected in (
            ("id", "differential-fuzz"),
            ("layer", "Layer 3b"),
            ("stage", "Stage 2c"),
            ("status", "active"),
        ):
            if bundle.get(field) != expected:
                _fail(errors, f"fuzz bundle {field} must be {expected}")
        if not isinstance(bundle.get("component"), str) or not bundle.get("component"):
            _fail(errors, "fuzz bundle component is missing")
        if bundle.get("profiles") != list(generator.PROFILES):
            _fail(errors, "fuzz bundle profiles do not match generator profiles")
        bounds = bundle.get("bounds")
        if not isinstance(bounds, dict):
            _fail(errors, "fuzz bundle bounds are missing")
            bounds = {}
        else:
            if set(bounds.keys()) != BUNDLE_BOUND_KEYS:
                _fail(errors, "fuzz bundle bounds must declare the exact accepted bound fields")
            for key, expected in REQUIRED_BOUNDS.items():
                if bounds.get(key) != expected:
                    _fail(errors, f"fuzz bundle bounds {key} must be {expected}")
            for key in (
                "compile_timeout_seconds",
                "run_timeout_seconds",
                "wall_budget_tier0_seconds",
                "wall_budget_tier1_seconds",
            ):
                value = bounds.get(key)
                if not isinstance(value, int) or isinstance(value, bool) or value <= 0:
                    _fail(errors, f"fuzz bundle bounds {key} must be a positive integer")
        tiers = bundle.get("tiers")
        if not isinstance(tiers, dict) or set(tiers.keys()) != {"tier0", "tier1"}:
            _fail(errors, "fuzz bundle tiers must declare tier0 and tier1")
        else:
            tier0 = tiers.get("tier0", {})
            tier1 = tiers.get("tier1", {})
            if not isinstance(tier0, dict) or tier0.get("smoke_seeds") != TIER0_SMOKE_SEEDS:
                _fail(errors, "tier0 smoke seed count must be four")
            elif tier0.get("max_program_lines") != 60 or tier0.get("max_functions") != 10:
                _fail(errors, "tier0 smoke limits must be 60 lines and 10 functions")
            if isinstance(tier0, dict):
                tier0_budget = tier0.get("wall_budget_seconds")
                if (
                    not isinstance(tier0_budget, int)
                    or isinstance(tier0_budget, bool)
                    or tier0_budget <= 0
                ):
                    _fail(errors, "tier0 wall budget must be a positive integer")
                elif bounds.get("wall_budget_tier0_seconds") != tier0_budget:
                    _fail(errors, "tier0 wall budget must match fuzz bundle bounds")
            if not isinstance(tier1, dict) or tier1.get("default_seed_count") != 32:
                _fail(errors, "tier1 default seed count must be 32")
            elif tier1.get("schedule_seed_count") != 128:
                _fail(errors, "tier1 schedule seed count must be 128")
            if isinstance(tier1, dict):
                tier1_budget = tier1.get("wall_budget_seconds")
                if (
                    not isinstance(tier1_budget, int)
                    or isinstance(tier1_budget, bool)
                    or tier1_budget <= 0
                ):
                    _fail(errors, "tier1 wall budget must be a positive integer")
                elif bounds.get("wall_budget_tier1_seconds") != tier1_budget:
                    _fail(errors, "tier1 wall budget must match fuzz bundle bounds")
                max_seeds = tier1.get("max_seeds")
                if (
                    not isinstance(max_seeds, int)
                    or isinstance(max_seeds, bool)
                    or max_seeds <= 0
                ):
                    _fail(errors, "tier1 max seeds must be a positive integer")
                elif max_seeds != bundle.get("seed_count"):
                    _fail(errors, "tier1 max seeds must match the seed catalog size")
                if (
                    isinstance(max_seeds, int)
                    and isinstance(tier1.get("default_seed_count"), int)
                    and tier1["default_seed_count"] > max_seeds
                ):
                    _fail(errors, "tier1 default seed count exceeds max seeds")
                if (
                    isinstance(max_seeds, int)
                    and isinstance(tier1.get("schedule_seed_count"), int)
                    and tier1.get("schedule_seed_count") > max_seeds
                ):
                    _fail(errors, "tier1 schedule seed count exceeds max seeds")
    coverage_contracts = bundle.get("coverage_contracts", [])
    if not isinstance(coverage_contracts, list) or not coverage_contracts:
        _fail(errors, "fuzz bundle coverage_contracts must be non-empty")
        coverage_contracts = []
    entries = _check_seed_catalog(script_dir, bundle, coverage_contracts, errors)
    catalog_seeds = {
        entry.get("seed") for entry in entries if isinstance(entry, dict) and isinstance(entry.get("seed"), int)
    }
    contracts_seen = {
        entry.get("coverage_contract") for entry in entries if isinstance(entry, dict)
    }
    _check_coverage_contracts(script_dir, coverage_contracts, contracts_seen, errors)
    regression_ids: set[str] = set()
    regression_dir = script_dir / "regression"
    if regression_dir.is_dir():
        for path in sorted(regression_dir.glob("*.json")):
            try:
                metadata = json.loads(path.read_bytes().decode("ascii"))
            except Exception:
                continue
            if isinstance(metadata, dict) and isinstance(metadata.get("id"), str):
                regression_ids.add(metadata["id"])
    mutation_specs = _check_mutations(script_dir, bundle, catalog_seeds, regression_ids, errors)
    _check_regressions(
        script_dir,
        bundle,
        coverage_contracts,
        mutation_specs,
        catalog_seeds,
        errors,
    )
    _check_admission(script_dir, bundle, errors)
    if errors:
        for error in errors:
            print(f"manifest contract FAIL: {error}", file=sys.stderr)
        return 2
    print("manifest contract OK")
    return 0
