"""Runner, manifest contract gate, and three-way differential oracle for Stage 2b."""

from __future__ import annotations

import copy
import json
import os
from pathlib import Path
import re
import selectors
import shutil
import subprocess
import sys
import time
from typing import Any, Optional

sys.dont_write_bytecode = True

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from interpreter import built_mir, coverage, machine  # noqa: E402
from interpreter.built_mir import DecodeError, Module  # noqa: E402
from interpreter.events import Outcome, TraceEvents  # noqa: E402
from interpreter.memory import (  # noqa: E402
    BoundExhausted,
    ModelError,
    TrapUB,
    UnsupportedModel,
)

EXPECTED_TARGET = "x86_64-unknown-linux-gnu"
MIN_HARNESSES = 16
MAX_HARNESSES = 24
MIN_TIER0_HARNESSES = 12
MAX_TIER0_HARNESSES = 18
MIN_MUTATIONS = 10
MIN_MIR_MUTATIONS = 5
MIN_INTERPRETER_MUTATIONS = 2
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
RUNTIME_MUTATION_FIELDS = {
    "global.runtime.literal.magnitude",
    "global.runtime.binary.op",
    "global.runtime.global_load.target",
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
    "global.constant.magnitude",
} | RUNTIME_MUTATION_FIELDS
PANIC_STDERR_PATTERN = re.compile(
    r"^zom: panic: forced-unwrap: main\.zom:[0-9]+:[0-9]+: "
    r"residual = <panic payload unavailable>\n$"
)
TCB_SUMMARY = [
    "Trusted: Python reference decoder and machine, zomc binary with its locked LLVM 22.1.8 build, cc linker, and runtime assets entry.o and libruntime.a.",
    "Reference model decodes Built MIR independently from compiler/mir binary framing and validates every MIR mutation with tests/tools/decode-built-mir.py.",
    "Borrow tag permissions are a Tree-Borrows-inspired heuristic with Disabled, Read, and Write states over abstract AllocationId slots, not host byte addresses.",
    "Shadow initialization tracks StorageLive, Assign, StorageDead, Deinitialize, fixed-array bounds, and value ownership of references; local module constant dependencies are validated for declared targets and acyclicity.",
    "Execution bounds: per-harness max_steps, max_stack_depth, max_allocations, max_output_bytes for interpreter and native stdout/stderr, compile timeout, and native run timeout.",
    "Fail-closed unknown: nontrivial user deinit and destructors, RFC 0070 dynamic initialization, writable module globals, multi-module input, cross-module constant dependencies, generic instances, indirect and code-pointer calls, task spawn and join, closures, raw pointer casts, extern Cdecl, SetDiscriminant, float, char, str, slice, and unsupported types.",
    "OPEN policies: language-level signed integer overflow semantics remain OPEN; the reference machine fails closed on overflow and does not freeze backend wrap behavior.",
    "Stage 2b boundary: deterministic curated corpus and mutation suite only; Stage 2c type and ownership directed fuzzing, coverage contracts, mutation self-tests, and automatic minimization are active in the differential fuzzing bundle.",
]


class ManifestFailure(Exception):
    def __init__(self, errors: list[str]):
        super().__init__("; ".join(errors))
        self.errors = errors


def usage() -> None:
    print(
        "usage: run.sh list | verify-manifest | self-test | run --tier tier0|tier1 "
        "[--harness ID] [--mutation]",
        file=sys.stderr,
    )


def sha256_bytes(data: bytes) -> str:
    import hashlib

    return hashlib.sha256(data).hexdigest()


def check_path_separators(value: Any, top_key: Optional[str], fail) -> None:
    if isinstance(value, dict):
        for child_key, child in value.items():
            if "/" in child_key or "\\" in child_key:
                fail("manifest contains a path separator in a key")
            check_path_separators(child, child_key if top_key is None else top_key, fail)
    elif isinstance(value, list):
        for child in value:
            check_path_separators(child, top_key, fail)
    elif isinstance(value, str):
        if "\\" in value or (top_key != "specifications" and "/" in value):
            fail("manifest contains a path separator")


def load_manifest_raw(path: Path) -> tuple[bytes, str]:
    raw = path.read_bytes()
    return raw, raw.decode("ascii")


def load_manifest(path: Path) -> dict:
    _, text = load_manifest_raw(path)
    return json.loads(text)


def _valid_positive_int(value: Any) -> bool:
    return isinstance(value, int) and not isinstance(value, bool) and value > 0


class Runner:
    def __init__(self, script_dir: Path, repo_root: Path):
        self.script_dir = script_dir
        self.repo_root = repo_root
        self.manifest_path = repo_root / "tests" / "formal" / "assurance-manifest.json"
        self.corpus_dir = script_dir / "corpus"
        self.expected_dir = script_dir / "expected"
        self.mutation_dir = script_dir / "mutations"
        self.official_decoder = repo_root / "tests" / "tools" / "decode-built-mir.py"

    # ------------------------------------------------------------------
    # Manifest contract
    # ------------------------------------------------------------------
    def verify_manifest(self) -> int:
        errors: list[str] = []

        def fail(message: str) -> None:
            errors.append(message)

        if not self.manifest_path.is_file():
            print(f"formal-differential: manifest missing: {self.manifest_path}", file=sys.stderr)
            return 2
        try:
            raw, text = load_manifest_raw(self.manifest_path)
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

        canonical = json.dumps(data, indent=2, sort_keys=True, ensure_ascii=True) + "\n"
        if canonical != text:
            fail("manifest is not canonical deterministic JSON (sorted keys, two-space indent, ASCII)")
        if data.get("contract") != "zom-assurance-manifest":
            fail("unexpected contract identifier")
        if data.get("manifest") != "zom-formal-assurance-manifest":
            fail("unexpected manifest identifier")
        check_path_separators(data, None, fail)
        if re.search(r"\d{4}-\d{2}-\d{2}", text):
            fail("manifest contains an ISO timestamp")
        if re.search(r"(?i)(?<![A-Za-z0-9_.-])v[0-9]+\b(?!\.[0-9])", text):
            fail("manifest contains an internal version token")
        if re.search(r"\b[A-Za-z0-9_]*V[0-9]+\b", text):
            fail("manifest contains an API generation token")
        if re.search(r"\b[0-9a-f]{40}\b", text):
            fail("manifest contains a 40-hex commit SHA")

        def walk(value: Any, key: Optional[str] = None) -> None:
            if isinstance(value, dict):
                for child_key, child in value.items():
                    if child_key.lower() in {item.lower() for item in FORBIDDEN_KEYS}:
                        fail(f"manifest contains forbidden key {child_key}")
                    walk(child, child_key)
            elif isinstance(value, list):
                for child in value:
                    walk(child, key)
            elif isinstance(value, str):
                if key != "sha256" and re.fullmatch(r"[0-9a-f]{64}", value):
                    fail(f"unexpected 64-hex value under key {key}")

        walk(data)

        layer = data.get("layer", "")
        if not isinstance(layer, str) or not all(
            token in layer for token in ("Layer 1", "Layer 2", "Layer 3a", "Layer 3b")
        ):
            fail("top-level layer must include Layer 1, Layer 2, Layer 3a, and Layer 3b")
        scope = data.get("scope", "")
        if not isinstance(scope, str) or "Stage 2b" not in scope or "Layer 3b" not in scope:
            fail("top-level scope must describe Stage 2b Layer 3b differential oracle")

        tools = data.get("tools", {})
        differential_tool = tools.get("differential", {}) if isinstance(tools, dict) else {}
        if not isinstance(differential_tool, dict):
            fail("tools.differential is missing")
            differential_tool = {}
        if differential_tool.get("name") != "differential-oracle":
            fail("tools.differential name is not differential-oracle")
        if differential_tool.get("stage") != "Stage 2b":
            fail("tools.differential stage must be Stage 2b")
        if differential_tool.get("layer") != "Layer 3b":
            fail("tools.differential layer must be Layer 3b")
        open_items = differential_tool.get("open_items")
        if not isinstance(open_items, list) or not open_items:
            fail("tools.differential open_items must be non-empty")
        else:
            open_text = " ".join(str(item) for item in open_items)
            for token in ("signed integer overflow", "deinit", "RFC 0070", "Stage 2c"):
                if token not in open_text:
                    fail(f"tools.differential open_items must mention {token}")

        tcb = data.get("tcb", [])
        tcb_classes = {
            str(item.get("class", ""))
            for item in tcb
            if isinstance(item, dict)
        }
        required_tcb = {
            "differential-reference-model",
            "differential-toolchain",
            "differential-unsupported-boundary",
            "differential-rfc0067-binding",
        }
        if not required_tcb.issubset(tcb_classes):
            missing = sorted(required_tcb - tcb_classes)
            fail(f"tcb ledger missing differential TCB declarations: {missing}")

        deferred = data.get("deferred_components", [])
        if not isinstance(deferred, list):
            fail("deferred_components must be a list")
            deferred = []
        deferred_json = json.dumps(deferred, sort_keys=True)
        for token in (
            "Stage 3",
            "Stage 2a",
            "x86-64",
            "AArch64",
            "OPEN",
            "deferred",
            "Stage 2c",
            "RFC 0070",
        ):
            if token not in deferred_json:
                fail(f"deferred_components missing {token} token")
        if "Stage 3 differential reference oracle" in deferred_json:
            fail("deferred_components still lists the broad Stage 3 differential deferral")
        alive2_entries = [
            item
            for item in deferred
            if isinstance(item, dict) and "Alive2" in str(item.get("component", ""))
        ]
        if not alive2_entries:
            fail("deferred_components missing the Alive2 Stage 3 entry")
        alive2_text = " ".join(
            str(item.get("component", "")) + " " + str(item.get("reason", ""))
            for item in alive2_entries
        )
        for token in ("Stage 2a", "x86-64", "AArch64", "OPEN", "deferred"):
            if token not in alive2_text:
                fail(f"Alive2 deferred entry must state {token}")
        stage2c_entries = [
            item
            for item in deferred
            if isinstance(item, dict)
            and "fuzzing" in str(item.get("component", "")).lower()
            and item.get("stage") == "Stage 2c"
        ]
        if not stage2c_entries:
            fail("deferred_components missing Stage 2c differential fuzzing entry")
        open_boundary_entries = [
            item
            for item in deferred
            if isinstance(item, dict) and item.get("status") == "OPEN"
        ]
        if not open_boundary_entries:
            fail("deferred_components missing explicit OPEN boundary entry")
        open_boundary_text = " ".join(
            str(item.get("component", "")) + " " + str(item.get("reason", ""))
            for item in open_boundary_entries
        )
        for token in ("deinit", "RFC 0070", "signed integer overflow"):
            if token not in open_boundary_text:
                fail(f"OPEN boundary deferred entry must state {token}")

        harnesses = data.get("differential_harnesses", [])
        if not isinstance(harnesses, list) or not harnesses:
            fail("differential_harnesses is missing or empty")
            harnesses = []
        corpus_files = sorted(path.name for path in self.corpus_dir.glob("*.zom"))
        expected_files = sorted(path.name for path in self.expected_dir.glob("*.json"))
        mutation_files = sorted(path.name for path in self.mutation_dir.glob("*.json"))
        if len(harnesses) < MIN_HARNESSES or len(harnesses) > MAX_HARNESSES:
            fail(
                f"differential_harnesses count {len(harnesses)} must be between "
                f"{MIN_HARNESSES} and {MAX_HARNESSES}"
            )
        manifest_ids = [item.get("id") for item in harnesses if isinstance(item, dict)]
        if len(set(manifest_ids)) != len(manifest_ids):
            fail("differential_harnesses contains duplicate ids")
        manifest_harness_files = sorted(
            str(item.get("harness")) for item in harnesses if isinstance(item, dict)
        )
        if manifest_harness_files != corpus_files:
            fail("differential_harnesses harness files do not match corpus source files")
        manifest_expected_files = sorted(
            str(item.get("expected")) for item in harnesses if isinstance(item, dict)
        )
        if manifest_expected_files != expected_files:
            fail("differential_harnesses expected files do not match expected contracts")

        mutations = data.get("differential_mutations", [])
        if not isinstance(mutations, list) or not mutations:
            fail("differential_mutations is missing or empty")
            mutations = []
        mutation_map: dict[str, dict] = {}
        for entry in mutations:
            if not isinstance(entry, dict):
                fail("differential_mutations entry must be an object")
                continue
            mid = entry.get("id")
            if not isinstance(mid, str) or not re.fullmatch(r"mutation-[a-z0-9-]+", mid):
                fail(f"invalid differential mutation id: {mid}")
                continue
            if mid in mutation_map:
                fail(f"duplicate differential mutation id: {mid}")
            mutation_map[mid] = entry
        manifest_mutation_files = sorted(
            str(entry.get("spec")) for entry in mutations if isinstance(entry, dict)
        )
        if manifest_mutation_files != mutation_files:
            fail("differential_mutations spec files do not match mutation JSON files")
        if len(mutations) < MIN_MUTATIONS:
            fail(f"differential mutations must declare at least {MIN_MUTATIONS} entries")

        tier0_count = 0
        total_harness_mutations = 0
        referenced_mutations: list[str] = []
        for harness in harnesses:
            if not isinstance(harness, dict):
                fail("differential_harnesses entry must be an object")
                continue
            hid = harness.get("id", "<missing>")
            for field in (
                "id",
                "component",
                "layer",
                "stage",
                "harness",
                "expected",
                "entry",
            ):
                if not isinstance(harness.get(field), str) or not harness.get(field):
                    fail(f"{hid}: missing {field}")
            if not re.fullmatch(r"differential-[a-z0-9-]+", str(hid)):
                fail(f"{hid}: invalid harness id")
            if harness.get("layer") != "Layer 3b":
                fail(f"{hid}: layer must be Layer 3b")
            if harness.get("stage") != "Stage 2b":
                fail(f"{hid}: stage must be Stage 2b")
            if harness.get("entry") != "entry":
                fail(f"{hid}: entry must be entry")
            harness_file = harness.get("harness")
            if not isinstance(harness_file, str) or harness_file not in corpus_files:
                fail(f"{hid}: harness source file missing: {harness_file}")
            else:
                try:
                    (self.corpus_dir / harness_file).read_bytes().decode("ascii")
                except UnicodeDecodeError:
                    fail(f"{hid}: corpus source is not ASCII: {harness_file}")
            expected_file = harness.get("expected")
            module_globals = harness.get("module_globals", False)
            if not isinstance(module_globals, bool):
                fail(f"{hid}: module_globals must be a boolean")
                module_globals = False
            if not isinstance(expected_file, str) or expected_file not in expected_files:
                fail(f"{hid}: expected file missing: {expected_file}")
            else:
                self._validate_expected(
                    hid,
                    self.expected_dir / expected_file,
                    fail,
                    requires_module_globals=module_globals,
                )
            for list_field in ("properties", "tcb"):
                value = harness.get(list_field)
                if not isinstance(value, list) or not value:
                    fail(f"{hid}: missing {list_field}")
                elif any(not isinstance(item, str) or not item.strip() for item in value):
                    fail(f"{hid}: {list_field} entries must be non-empty strings")
            tiers = harness.get("tiers")
            if not isinstance(tiers, list) or not tiers:
                fail(f"{hid}: tiers missing or empty")
                tiers = []
            if any(tier not in ("tier0", "tier1") for tier in tiers):
                fail(f"{hid}: tiers must be tier0 or tier1")
            if "tier1" not in tiers:
                fail(f"{hid}: tiers must include tier1")
            if "tier0" in tiers:
                tier0_count += 1
            bounds = harness.get("bounds")
            if not isinstance(bounds, dict):
                fail(f"{hid}: bounds missing")
            else:
                for field in (
                    "max_steps",
                    "max_stack_depth",
                    "max_allocations",
                    "max_output_bytes",
                    "compile_timeout_seconds",
                    "run_timeout_seconds",
                ):
                    if not _valid_positive_int(bounds.get(field)):
                        fail(f"{hid}: bounds {field} must be a positive integer")
            harness_mutations = harness.get("mutations")
            if not isinstance(harness_mutations, list):
                fail(f"{hid}: mutations must be a list")
                harness_mutations = []
            for mid in harness_mutations:
                if not isinstance(mid, str) or mid not in mutation_map:
                    fail(f"{hid}: reference to unknown mutation {mid}")
                    continue
                referenced_mutations.append(mid)
                total_harness_mutations += 1
                if mutation_map[mid].get("harness") != hid:
                    fail(f"{hid}: mutation {mid} targets a different harness")
        if tier0_count < MIN_TIER0_HARNESSES or tier0_count > MAX_TIER0_HARNESSES:
            fail(
                f"tier0 harness count {tier0_count} must be between "
                f"{MIN_TIER0_HARNESSES} and {MAX_TIER0_HARNESSES}"
            )
        if sorted(referenced_mutations) != sorted(mutation_map.keys()):
            fail("harness mutations references must match differential_mutations exactly")
        if total_harness_mutations != len(mutation_map):
            fail("each differential mutation must be referenced exactly once")

        kind_counts = {"mir": 0, "interpreter": 0}
        fault_classes: set[str] = set()
        tier0_mutations = 0
        harness_tier0_ids = {
            item.get("id")
            for item in harnesses
            if isinstance(item, dict) and isinstance(item.get("tiers"), list)
            and "tier0" in item.get("tiers", [])
        }
        for mid, entry in mutation_map.items():
            for field in ("id", "spec", "harness", "kind", "fault_class", "summary"):
                if not isinstance(entry.get(field), str) or not entry.get(field):
                    fail(f"mutation {mid}: missing {field}")
            if entry.get("kind") not in ("mir", "interpreter"):
                fail(f"mutation {mid}: kind must be mir or interpreter")
            else:
                kind_counts[entry["kind"]] += 1
            if entry.get("expect_kill") is not True:
                fail(f"mutation {mid}: expect_kill must be true")
            if isinstance(entry.get("fault_class"), str):
                fault_classes.add(entry["fault_class"])
            if entry.get("harness") in harness_tier0_ids:
                tier0_mutations += 1
            spec_name = entry.get("spec")
            if not isinstance(spec_name, str) or spec_name not in mutation_files:
                fail(f"mutation {mid}: spec file missing: {spec_name}")
                continue
            self._validate_mutation_spec(mid, self.mutation_dir / spec_name, entry, fail)
        if kind_counts["mir"] < MIN_MIR_MUTATIONS:
            fail(f"differential mutations need at least {MIN_MIR_MUTATIONS} MIR mutations")
        if kind_counts["interpreter"] < MIN_INTERPRETER_MUTATIONS:
            fail(
                f"differential mutations need at least {MIN_INTERPRETER_MUTATIONS} "
                "interpreter meta mutations"
            )
        if len(fault_classes) < 8:
            fail("differential mutations must cover at least 8 distinct fault classes")
        if tier0_mutations < 6:
            fail("tier0 harnesses must carry at least 6 differential mutations")

        if errors:
            for error in errors:
                print(f"manifest contract FAIL: {error}", file=sys.stderr)
            return 2
        print("manifest contract OK")
        return 0

    def _validate_expected(
        self,
        hid: str,
        path: Path,
        fail,
        requires_module_globals: bool = False,
    ) -> Optional[dict]:
        try:
            raw = path.read_bytes()
            text = raw.decode("ascii")
            data = json.loads(text)
        except (OSError, UnicodeDecodeError, json.JSONDecodeError) as error:
            fail(f"{hid}: expected contract is not valid ASCII JSON: {error}")
            return None
        if not isinstance(data, dict):
            fail(f"{hid}: expected contract must be an object")
            return None
        if data.get("harness") != hid:
            fail(f"{hid}: expected contract harness id mismatch")
        mode = data.get("mode")
        if mode not in ("normal", "panic-forced-unwrap"):
            fail(f"{hid}: expected contract mode is invalid")
        exit_code = data.get("exit_code")
        if not isinstance(exit_code, int) or isinstance(exit_code, bool):
            fail(f"{hid}: expected exit_code must be an integer")
        stdout = data.get("stdout")
        stderr = data.get("stderr")
        if not isinstance(stdout, str) or not isinstance(stderr, str):
            fail(f"{hid}: expected stdout and stderr must be strings")
        if mode == "normal":
            if isinstance(exit_code, int) and not (0 <= exit_code <= 125 and exit_code != 101):
                fail(f"{hid}: normal exit_code must be in 0..125 and not 101")
            if stdout != "" or stderr != "":
                fail(f"{hid}: normal harness expected stdout and stderr must be empty")
        elif mode == "panic-forced-unwrap":
            if exit_code != 101:
                fail(f"{hid}: panic-forced-unwrap exit_code must be 101")
            if stdout != "":
                fail(f"{hid}: panic-forced-unwrap stdout must be empty")
            if not isinstance(stderr, str) or PANIC_STDERR_PATTERN.fullmatch(stderr) is None:
                fail(f"{hid}: panic-forced-unwrap stderr must be one exact panic line")
            if isinstance(stderr, str) and stderr.count("\n") != 1:
                fail(f"{hid}: panic-forced-unwrap stderr must contain one newline")
        coverage_contract = data.get("coverage")
        for error in coverage.validate_contract_shape(
            coverage_contract, requires_module_globals=requires_module_globals
        ):
            fail(f"{hid}: {error}")
        if isinstance(coverage_contract, dict):
            panics = coverage_contract.get("required_panics", [])
            if mode == "panic-forced-unwrap":
                if "forced-unwrap" not in panics:
                    fail(f"{hid}: panic harness must require forced-unwrap panic event")
            elif panics:
                fail(f"{hid}: normal harness must not require panic events")
        return data

    def _validate_mutation_spec(
        self,
        mid: str,
        path: Path,
        entry: dict,
        fail,
    ) -> None:
        try:
            text = path.read_bytes().decode("ascii")
            spec = json.loads(text)
        except (OSError, UnicodeDecodeError, json.JSONDecodeError) as error:
            fail(f"mutation {mid}: spec is not valid ASCII JSON: {error}")
            return
        if not isinstance(spec, dict):
            fail(f"mutation {mid}: spec must be an object")
            return
        for field in ("id", "harness", "kind", "fault_class", "summary"):
            if spec.get(field) != entry.get(field):
                fail(f"mutation {mid}: spec {field} does not match manifest")
        if spec.get("expect_kill") is not True:
            fail(f"mutation {mid}: spec expect_kill must be true")
        kind = entry.get("kind")
        if kind == "mir":
            selector = spec.get("selector")
            replacement = spec.get("replacement")
            if not isinstance(selector, dict):
                fail(f"mutation {mid}: MIR spec selector must be an object")
                return
            field = selector.get("field")
            if not isinstance(field, str):
                fail(f"mutation {mid}: selector field must be a string")
                return
            if not (
                field in MIR_MUTATION_FIELDS
                or re.fullmatch(
                    r"rvalue\.global-addr\.projections\[[0-9]+\]\.index_local", field
                )
                is not None
            ):
                fail(f"mutation {mid}: unsupported selector field: {field}")
                return
            if field == "global.constant.magnitude":
                global_index = selector.get("global")
                if (
                    not isinstance(global_index, int)
                    or isinstance(global_index, bool)
                    or global_index < 0
                ):
                    fail(f"mutation {mid}: selector global must be a non-negative integer")
            elif field in RUNTIME_MUTATION_FIELDS:
                global_index = selector.get("global")
                if (
                    not isinstance(global_index, int)
                    or isinstance(global_index, bool)
                    or global_index < 0
                ):
                    fail(f"mutation {mid}: selector global must be a non-negative integer")
                operation_index = selector.get("operation")
                if (
                    not isinstance(operation_index, int)
                    or isinstance(operation_index, bool)
                    or operation_index < 0
                ):
                    fail(f"mutation {mid}: selector operation must be a non-negative integer")
            else:
                if not isinstance(selector.get("function"), str) or not selector.get("function"):
                    fail(f"mutation {mid}: selector function must be a non-empty string")
                if not _valid_positive_int(selector.get("block")):
                    fail(f"mutation {mid}: selector block must be a positive integer")
                if selector.get("terminator") is True:
                    pass
                elif not isinstance(selector.get("statement"), int) or isinstance(
                    selector.get("statement"), bool
                ) or selector.get("statement", -1) < 0:
                    fail(f"mutation {mid}: selector statement must be a non-negative integer")
            if not isinstance(replacement, dict) or len(replacement) != 1:
                fail(f"mutation {mid}: replacement must contain exactly one operation")
            else:
                key = next(iter(replacement))
                value = replacement[key]
                if key == "byte":
                    if not isinstance(value, int) or isinstance(value, bool) or not 0 <= value <= 255:
                        fail(f"mutation {mid}: byte replacement must be 0..255")
                elif key == "uint32":
                    if not isinstance(value, int) or isinstance(value, bool) or not 1 <= value <= 0xFFFFFFFF:
                        fail(f"mutation {mid}: uint32 replacement is invalid")
                elif key == "integer":
                    if not isinstance(value, int) or isinstance(value, bool) or value < 0:
                        fail(f"mutation {mid}: integer replacement must be non-negative")
                else:
                    fail(f"mutation {mid}: unknown replacement operation: {key}")
                if field in (
                    "global.constant.magnitude",
                    "global.runtime.literal.magnitude",
                    "global.runtime.global_load.target",
                ) and key != "integer":
                    fail(f"mutation {mid}: {field} requires an integer replacement")
                elif field == "global.runtime.binary.op" and key != "byte":
                    fail(f"mutation {mid}: {field} requires a byte replacement")
        elif kind == "interpreter":
            hook = spec.get("hook")
            if hook not in machine.META_MUTATIONS:
                fail(f"mutation {mid}: unknown interpreter meta mutation hook: {hook}")

    # ------------------------------------------------------------------
    # Listing and tool discovery
    # ------------------------------------------------------------------
    def list_harnesses(self) -> int:
        try:
            data = load_manifest(self.manifest_path)
        except Exception as error:
            print(f"formal-differential: cannot read manifest: {error}", file=sys.stderr)
            return 2
        harnesses = data.get("differential_harnesses")
        if not isinstance(harnesses, list):
            print("formal-differential: manifest lacks differential_harnesses", file=sys.stderr)
            return 2
        for harness in harnesses:
            tiers = ",".join(harness.get("tiers", []))
            mutations = ",".join(harness.get("mutations", []))
            print(
                f"{harness.get('id')}\ttiers={tiers}\tharness={harness.get('harness')}"
                f"\tmutations={mutations}"
            )
        return 0

    def _probe_llvm(self) -> dict:
        candidates = []
        env_config = os.environ.get("LLVM_CONFIG", "")
        if env_config:
            candidates.append(env_config)
        candidates.append(str(Path.home() / "toolchains" / "llvm22" / "bin" / "llvm-config"))
        for name in ("llvm-config-22", "llvm-config"):
            found = shutil.which(name)
            if found:
                candidates.append(found)
        for candidate in candidates:
            path = Path(candidate)
            if not path.is_file() or not os.access(path, os.X_OK):
                continue
            try:
                proc = subprocess.run(
                    [str(path), "--version"],
                    capture_output=True,
                    text=True,
                    timeout=15,
                    stdin=subprocess.DEVNULL,
                )
            except (OSError, subprocess.TimeoutExpired):
                continue
            if proc.returncode == 0 and proc.stdout.strip():
                return {"release": proc.stdout.strip(), "source": str(path)}
        return {"release": "unavailable", "source": "none"}

    def self_test(self) -> int:
        zomc_env = os.environ.get("ZOMC_BIN", "")
        if not zomc_env:
            print("formal-differential: ZOMC_BIN is not set", file=sys.stderr)
            return 2
        zomc = Path(zomc_env)
        if not zomc.is_file() or not os.access(zomc, os.X_OK):
            print(f"formal-differential: invalid ZOMC_BIN: {zomc_env}", file=sys.stderr)
            return 2
        import tempfile

        source = (
            "struct Empty {}\n"
            "let scalar: i32 = 17;\n"
            "let array_value: [i32; 3] = [2, 3, 5];\n"
            "let empty_value: Empty = Empty {};\n"
            "fn read_scalar() -> i32 { return scalar; }\n"
            "fn project_array(index: u64) -> i32 {\n"
            "  let element = &array_value[index];\n"
            "  return *element;\n"
            "}\n"
            "fn read_empty() -> i32 {\n"
            "  let reference = &empty_value;\n"
            "  return 1;\n"
            "}\n"
            "fn entry() -> i32 { let a = read_scalar(); let b = read_empty(); return a + b; }\n"
        )
        with tempfile.TemporaryDirectory(prefix="zom-differential-self-test-") as temporary:
            root = Path(temporary)
            (root / "src").mkdir()
            (root / "src" / "main.zom").write_text(source, encoding="ascii")
            (root / "Zom.toml").write_text(
                '[package]\nname = "oracle"\nversion = "0.1.0"\nedition = "2026"\n\n'
                '[[bin]]\nname = "oracle"\npath = "src/main.zom"\n',
                encoding="ascii",
            )
            command = [
                str(zomc),
                "compile",
                "--manifest-path",
                str(root / "Zom.toml"),
                "--package",
                "oracle",
                "--bin",
                "oracle",
                "--emit=mir",
            ]
            proc = subprocess.run(
                command,
                cwd=root,
                capture_output=True,
                timeout=60,
                check=False,
            )
            if proc.returncode != 0 or not proc.stdout:
                print("formal-differential self-test: failed to compile fixture", file=sys.stderr)
                return 1
            try:
                dump = proc.stdout.decode("ascii")
                module = built_mir.decode_dump(dump)
            except (UnicodeDecodeError, DecodeError) as error:
                print(f"formal-differential self-test: fixture decode failed: {error}", file=sys.stderr)
                return 1
            bounds = machine.Bounds(10000, 64, 1024, 4096)
            source_bytes = source.encode("ascii")
            if not module.globals or module.globals[0].mutability_offset is None:
                print("formal-differential self-test: fixture has no mutable-capable global", file=sys.stderr)
                return 1
            declaration = module.globals[0]
            writable_lines = list(module.dump_lines)
            writable_bytes = bytearray(declaration.record_bytes)
            writable_bytes[declaration.mutability_offset] = 2
            writable_lines[declaration.hex_line_index or 0] = bytes(writable_bytes).hex()
            try:
                built_mir.decode_dump(built_mir.render_dump_from_lines(writable_lines))
            except DecodeError:
                print("negative self-test: writable-static-without-runtime: rejected")
            else:
                print(
                    "formal-differential self-test: writable static without runtime action was accepted",
                    file=sys.stderr,
                )
                return 1
            bad_kind_lines = list(module.dump_lines)
            bad_kind = bytearray(declaration.record_bytes)
            if declaration.mutability_offset is None:
                print("formal-differential self-test: global has no mutability offset", file=sys.stderr)
                return 1
            bad_kind[declaration.mutability_offset - 1] = 0x11
            bad_kind_lines[declaration.hex_line_index or 0] = bytes(bad_kind).hex()
            bad_kind_dump = built_mir.render_dump_from_lines(bad_kind_lines)
            try:
                built_mir.decode_dump(bad_kind_dump)
            except DecodeError:
                print("negative self-test: corrupted-global-kind: rejected")
            else:
                print(
                    "formal-differential self-test: corrupted global kind was accepted",
                    file=sys.stderr,
                )
                return 1
            bad_kind_dump_path = root / "bad-kind.mir"
            bad_kind_dump_path.write_text(bad_kind_dump, encoding="ascii")
            decoder_proc = subprocess.run(
                [sys.executable, str(self.official_decoder), str(bad_kind_dump_path),
                 str(root / "src" / "main.zom")],
                capture_output=True,
                timeout=60,
                check=False,
            )
            if decoder_proc.returncode == 0:
                print(
                    "formal-differential self-test: official decoder accepted corrupted global kind",
                    file=sys.stderr,
                )
                return 1
            print("negative self-test: official-decoder-corrupted-global-kind: rejected")
            runtime_flag_lines = list(module.dump_lines)
            runtime_flag = bytearray(declaration.record_bytes)
            runtime_flag[-1] = 1
            runtime_flag_lines[declaration.hex_line_index or 0] = bytes(runtime_flag).hex()
            runtime_flag_dump = built_mir.render_dump_from_lines(runtime_flag_lines)
            try:
                built_mir.decode_dump(runtime_flag_dump)
            except DecodeError:
                print("negative self-test: runtime-flag-without-action: rejected")
            else:
                print(
                    "formal-differential self-test: runtime flag without action was accepted",
                    file=sys.stderr,
                )
                return 1
            runtime_flag_dump_path = root / "runtime-flag-without-action.mir"
            runtime_flag_dump_path.write_text(runtime_flag_dump, encoding="ascii")
            decoder_proc = subprocess.run(
                [sys.executable, str(self.official_decoder), str(runtime_flag_dump_path),
                 str(root / "src" / "main.zom")],
                capture_output=True,
                timeout=60,
                check=False,
            )
            if decoder_proc.returncode == 0:
                print(
                    "formal-differential self-test: official decoder accepted runtime flag without action",
                    file=sys.stderr,
                )
                return 1
            print("negative self-test: official-decoder-runtime-flag-without-action: rejected")
            global_address = None
            for function in module.functions:
                for block in function.blocks:
                    for statement in block.statements:
                        if (
                            statement.kind == "assign"
                            and statement.rvalue is not None
                            and statement.rvalue.kind == "global-addr"
                            and statement.rvalue.projections
                        ):
                            global_address = (function, statement.rvalue)
                            break
                    if global_address is not None:
                        break
                if global_address is not None:
                    break
            if global_address is None:
                print(
                    "formal-differential self-test: fixture has no projected global address",
                    file=sys.stderr,
                )
                return 1
            address_function, address_rvalue = global_address
            projection = address_rvalue.projections[0]
            input_type = projection.input_type.raw
            result_type = projection.result_type.raw
            payload = bytearray(
                bytes.fromhex(module.dump_lines[address_function.hex_line_index or 0])
            )
            projection_offset = projection.tag_offset
            original_size = (
                1
                + 8
                + len(input_type)
                + 8
                + len(result_type)
                + 4
            )
            replacement = (
                bytes([6])
                + len(input_type).to_bytes(8, "big")
                + input_type
                + len(result_type).to_bytes(8, "big")
                + result_type
                + (0).to_bytes(4, "big")
                + bytes([0])
            )
            payload = (
                payload[:projection_offset]
                + replacement
                + payload[projection_offset + original_size:]
            )
            positional_lines = list(module.dump_lines)
            header_index = (address_function.hex_line_index or 0) - 1
            header = re.fullmatch(
                r"--- function ([0-9]+) bytes ([1-9][0-9]*) ---",
                positional_lines[header_index],
            )
            if header is None:
                print("formal-differential self-test: bad function header", file=sys.stderr)
                return 1
            positional_lines[header_index] = (
                f"--- function {header.group(1)} bytes {len(payload)} ---"
            )
            positional_lines[address_function.hex_line_index or 0] = bytes(payload).hex()
            positional_dump = built_mir.render_dump_from_lines(positional_lines)
            try:
                built_mir.decode_dump(positional_dump)
            except DecodeError:
                print("negative self-test: global-positional-projection: rejected")
            else:
                print(
                    "formal-differential self-test: positional-field global projection was accepted",
                    file=sys.stderr,
                )
                return 1
            positional_dump_path = root / "positional.mir"
            positional_dump_path.write_text(positional_dump, encoding="ascii")
            decoder_proc = subprocess.run(
                [sys.executable, str(self.official_decoder), str(positional_dump_path),
                 str(root / "src" / "main.zom")],
                capture_output=True,
                timeout=60,
                check=False,
            )
            if decoder_proc.returncode == 0:
                print(
                    "formal-differential self-test: official decoder accepted positional projection",
                    file=sys.stderr,
                )
                return 1
            print("negative self-test: official-decoder-global-positional-projection: rejected")
            mutated_kind_module = copy.deepcopy(module)
            mutated_kind_module.globals[0].definition_kind = "constant"
            try:
                machine.Machine(mutated_kind_module, source_bytes, bounds)
            except DecodeError:
                print("negative self-test: machine-corrupted-global-kind: rejected")
            else:
                print(
                    "formal-differential self-test: machine accepted non-static global reference",
                    file=sys.stderr,
                )
                return 1
            mutated_projection_module = copy.deepcopy(module)
            for function in mutated_projection_module.functions:
                for block in function.blocks:
                    for statement in block.statements:
                        if (
                            statement.kind == "assign"
                            and statement.rvalue is not None
                            and statement.rvalue.kind == "global-addr"
                            and statement.rvalue.projections
                        ):
                            statement.rvalue.projections[0].kind = "positional-field"
            try:
                machine.Machine(mutated_projection_module, source_bytes, bounds)
            except DecodeError:
                print("negative self-test: machine-global-positional-projection: rejected")
            else:
                print(
                    "formal-differential self-test: machine accepted positional projection",
                    file=sys.stderr,
                )
                return 1
            dynamic = copy.deepcopy(module)
            dynamic.functions[0].source_definition_kind = "static"
            multi = copy.deepcopy(module)
            multi.module_count = 2
            cases = (
                ("dynamic-initializer", dynamic, "module initializer"),
                ("multi-module", multi, "multi-module"),
            )
            for label, candidate, marker in cases:
                try:
                    machine.Machine(candidate, source_bytes, bounds)
                except UnsupportedModel as error:
                    if marker not in str(error):
                        print(
                            f"formal-differential self-test: {label} wrong error: {error}",
                            file=sys.stderr,
                        )
                        return 1
                    print(f"negative self-test: {label}: {error}")
                else:
                    print(
                        f"formal-differential self-test: {label} did not fail closed",
                        file=sys.stderr,
                    )
                    return 1
            rem_source = (
                "struct Empty {}\n"
                "mut seed: i32 = 7;\n"
                "mut rem_value: i32 = seed % 3;\n"
                "fn entry() -> i32 { return rem_value; }\n"
            )
            rem_root = root / "rem"
            (rem_root / "src").mkdir(parents=True)
            (rem_root / "src" / "main.zom").write_text(rem_source, encoding="ascii")
            (rem_root / "Zom.toml").write_text(
                '[package]\nname = "rem"\nversion = "0.1.0"\nedition = "2026"\n\n'
                '[[bin]]\nname = "rem"\npath = "src/main.zom"\n',
                encoding="ascii",
            )
            rem_proc = subprocess.run(
                [
                    str(zomc),
                    "compile",
                    "--manifest-path",
                    str(rem_root / "Zom.toml"),
                    "--package",
                    "rem",
                    "--bin",
                    "rem",
                    "--emit=mir",
                ],
                cwd=rem_root,
                capture_output=True,
                timeout=60,
                check=False,
            )
            if rem_proc.returncode != 0 or not rem_proc.stdout:
                print("formal-differential self-test: failed to compile remainder fixture",
                      file=sys.stderr)
                return 1
            try:
                rem_dump = rem_proc.stdout.decode("ascii")
                rem_module = built_mir.decode_dump(rem_dump)
            except (UnicodeDecodeError, DecodeError) as error:
                print(f"formal-differential self-test: remainder decode failed: {error}",
                      file=sys.stderr)
                return 1
            rem_dump_path = root / "remainder.mir"
            rem_dump_path.write_text(rem_dump, encoding="ascii")
            decoder_proc = subprocess.run(
                [sys.executable, str(self.official_decoder), str(rem_dump_path),
                 str(rem_root / "src" / "main.zom")],
                capture_output=True,
                timeout=60,
                check=False,
            )
            if decoder_proc.returncode != 0:
                print(
                    "formal-differential self-test: official decoder rejected remainder fixture: "
                    f"{decoder_proc.stderr.decode('utf-8', 'replace')}",
                    file=sys.stderr,
                )
                return 1
            print("positive self-test: remainder-runtime-initializer: decoded by both decoders")
            rem_global = None
            for declaration in rem_module.globals:
                if declaration.runtime_initialized and any(
                    operation.kind == "binary" and operation.operation == 0x10
                    for operation in declaration.runtime_operations
                ):
                    rem_global = declaration
                    break
            if rem_global is None or rem_global.mutability_offset is None:
                print(
                    "formal-differential self-test: remainder fixture has no rem runtime initializer",
                    file=sys.stderr,
                )
                return 1
            bad_mutable = bytearray(rem_global.record_bytes)
            bad_mutable[rem_global.mutability_offset - 1] = 0x11
            mutable_lines = list(rem_module.dump_lines)
            mutable_lines[rem_global.hex_line_index or 0] = bytes(bad_mutable).hex()
            mutable_dump = built_mir.render_dump_from_lines(mutable_lines)
            try:
                built_mir.decode_dump(mutable_dump)
            except DecodeError:
                print("negative self-test: mutable-constant-global-kind: rejected")
            else:
                print(
                    "formal-differential self-test: mutable constant global kind was accepted",
                    file=sys.stderr,
                )
                return 1
            mutable_dump_path = root / "mutable-constant-kind.mir"
            mutable_dump_path.write_text(mutable_dump, encoding="ascii")
            decoder_proc = subprocess.run(
                [sys.executable, str(self.official_decoder), str(mutable_dump_path),
                 str(rem_root / "src" / "main.zom")],
                capture_output=True,
                timeout=60,
                check=False,
            )
            if decoder_proc.returncode == 0:
                print(
                    "formal-differential self-test: official decoder accepted mutable constant "
                    "global kind",
                    file=sys.stderr,
                )
                return 1
            print("negative self-test: official-decoder-mutable-constant-global-kind: rejected")
            rem_operations = rem_global.runtime_operations
            rem_record = rem_global.record_bytes
            first_operation = rem_operations[0]
            final_store = rem_operations[-1]
            operations_end = len(rem_record) - 8 - 32 * len(rem_global.runtime_dependencies)
            count_offset = first_operation.offset - 8
            recorded_count = int.from_bytes(
                rem_record[count_offset:first_operation.offset], "big"
            )
            if (
                final_store.kind != "global-store"
                or recorded_count != len(rem_operations)
                or final_store.offset >= operations_end
            ):
                print(
                    "formal-differential self-test: cannot locate remainder runtime operations",
                    file=sys.stderr,
                )
                return 1
            store_bytes = rem_record[final_store.offset:operations_end]
            nonfinal = bytearray(rem_record[:operations_end])
            nonfinal += store_bytes
            nonfinal += rem_record[operations_end:]
            nonfinal[count_offset:first_operation.offset] = (
                recorded_count + 1
            ).to_bytes(8, "big")
            nonfinal_lines = list(rem_module.dump_lines)
            header_index = (rem_global.hex_line_index or 0) - 1
            header = re.fullmatch(
                r"--- global ([0-9]+) bytes ([1-9][0-9]*) ---",
                nonfinal_lines[header_index],
            )
            if header is None:
                print("formal-differential self-test: bad global header", file=sys.stderr)
                return 1
            nonfinal_lines[header_index] = (
                f"--- global {header.group(1)} bytes {len(nonfinal)} ---"
            )
            nonfinal_lines[rem_global.hex_line_index or 0] = bytes(nonfinal).hex()
            nonfinal_dump = built_mir.render_dump_from_lines(nonfinal_lines)
            try:
                built_mir.decode_dump(nonfinal_dump)
            except DecodeError:
                print("negative self-test: nonfinal-global-store: rejected")
            else:
                print(
                    "formal-differential self-test: non-final global-store was accepted",
                    file=sys.stderr,
                )
                return 1
            nonfinal_dump_path = root / "nonfinal-global-store.mir"
            nonfinal_dump_path.write_text(nonfinal_dump, encoding="ascii")
            decoder_proc = subprocess.run(
                [sys.executable, str(self.official_decoder), str(nonfinal_dump_path),
                 str(rem_root / "src" / "main.zom")],
                capture_output=True,
                timeout=60,
                check=False,
            )
            if decoder_proc.returncode == 0:
                print(
                    "formal-differential self-test: official decoder accepted non-final "
                    "global-store",
                    file=sys.stderr,
                )
                return 1
            print("negative self-test: official-decoder-nonfinal-global-store: rejected")
            globals_source = (
                "struct Empty {}\n"
                "const frozen: i32 = 4;\n"
                "let plain: i32 = 5;\n"
                "mut seed: i32 = 1;\n"
                "mut wide: i64 = 7;\n"
                "mut derived: i32 = seed + 2;\n"
                "mut later: i32 = 3;\n"
                "fn entry() -> i32 { return derived; }\n"
            )
            globals_root = root / "globals"
            (globals_root / "src").mkdir(parents=True)
            (globals_root / "src" / "main.zom").write_text(globals_source, encoding="ascii")
            (globals_root / "Zom.toml").write_text(
                '[package]\nname = "globals"\nversion = "0.1.0"\nedition = "2026"\n\n'
                '[[bin]]\nname = "globals"\npath = "src/main.zom"\n',
                encoding="ascii",
            )
            globals_proc = subprocess.run(
                [
                    str(zomc),
                    "compile",
                    "--manifest-path",
                    str(globals_root / "Zom.toml"),
                    "--package",
                    "globals",
                    "--bin",
                    "globals",
                    "--emit=mir",
                ],
                cwd=globals_root,
                capture_output=True,
                timeout=60,
                check=False,
            )
            if globals_proc.returncode != 0 or not globals_proc.stdout:
                print(
                    "formal-differential self-test: failed to compile malformed-global fixture",
                    file=sys.stderr,
                )
                return 1
            try:
                globals_dump = globals_proc.stdout.decode("ascii")
                globals_module = built_mir.decode_dump(globals_dump)
            except (UnicodeDecodeError, DecodeError) as error:
                print(
                    f"formal-differential self-test: malformed-global fixture decode failed: {error}",
                    file=sys.stderr,
                )
                return 1
            by_ordinal = {declaration.source_ordinal: declaration for declaration in globals_module.globals}
            if len(by_ordinal) != 6 or any(index not in by_ordinal for index in range(6)):
                print(
                    "formal-differential self-test: malformed-global fixture lacks six globals",
                    file=sys.stderr,
                )
                return 1
            frozen_declaration = by_ordinal[0]
            plain_declaration = by_ordinal[1]
            wide_declaration = by_ordinal[3]
            derived_declaration = by_ordinal[4]
            later_declaration = by_ordinal[5]
            load_node = next(
                (
                    operation
                    for operation in derived_declaration.runtime_operations
                    if operation.kind == "global-load"
                ),
                None,
            )
            if (
                load_node is None
                or load_node.definition_offset is None
                or frozen_declaration.mutability_offset is None
                or plain_declaration.mutability_offset is None
            ):
                print(
                    "formal-differential self-test: malformed-global fixture lacks offsets",
                    file=sys.stderr,
                )
                return 1
            def render_patch(declaration, patches):
                record = bytearray(declaration.record_bytes)
                for offset, payload in patches:
                    if offset is None or offset < 0 or offset + len(payload) > len(record):
                        return None
                    record[offset : offset + len(payload)] = payload
                if declaration.hex_line_index is None:
                    return None
                lines = list(globals_module.dump_lines)
                lines[declaration.hex_line_index] = bytes(record).hex()
                return built_mir.render_dump_from_lines(lines)
            def reject_both_decoders(label, dump_text):
                try:
                    built_mir.decode_dump(dump_text)
                except DecodeError:
                    pass
                else:
                    print(
                        f"formal-differential self-test: {label} was accepted by reference decoder",
                        file=sys.stderr,
                    )
                    return 1
                dump_path = root / f"malformed-{label}.mir"
                dump_path.write_text(dump_text, encoding="ascii")
                decoder_proc = subprocess.run(
                    [
                        sys.executable,
                        str(self.official_decoder),
                        str(dump_path),
                        str(globals_root / "src" / "main.zom"),
                    ],
                    capture_output=True,
                    timeout=60,
                    check=False,
                )
                if decoder_proc.returncode == 0:
                    print(
                        f"formal-differential self-test: {label} was accepted by official decoder",
                        file=sys.stderr,
                    )
                    return 1
                print(f"negative self-test: {label}: rejected by both decoders")
                return 0
            if len(derived_declaration.runtime_dependencies) != 1:
                print(
                    "formal-differential self-test: malformed-global fixture lacks a dependency",
                    file=sys.stderr,
                )
                return 1
            dependency_offset = derived_declaration.record_bytes.rfind(
                derived_declaration.runtime_dependencies[0]
            )
            if dependency_offset < 0:
                print(
                    "formal-differential self-test: malformed-global fixture lacks dependency bytes",
                    file=sys.stderr,
                )
                return 1
            malformed_cases = (
                (
                    "global-kind-invalid",
                    frozen_declaration,
                    [(frozen_declaration.mutability_offset - 1, b"\x02")],
                ),
                (
                    "global-mutability-invalid",
                    frozen_declaration,
                    [(frozen_declaration.mutability_offset, b"\x7f")],
                ),
                (
                    "mutable-static-without-runtime",
                    plain_declaration,
                    [
                        (plain_declaration.mutability_offset - 1, b"\x12"),
                        (plain_declaration.mutability_offset, b"\x02"),
                    ],
                ),
                (
                    "runtime-global-load-self",
                    derived_declaration,
                    [(load_node.definition_offset, derived_declaration.definition_key)],
                ),
                (
                    "runtime-global-load-undeclared",
                    derived_declaration,
                    [(load_node.definition_offset, b"\xcd" * 32)],
                ),
                (
                    "runtime-global-load-const",
                    derived_declaration,
                    [(load_node.definition_offset, frozen_declaration.definition_key)],
                ),
                (
                    "runtime-global-load-immutable",
                    derived_declaration,
                    [(load_node.definition_offset, plain_declaration.definition_key)],
                ),
                (
                    "runtime-global-load-type",
                    derived_declaration,
                    [(load_node.definition_offset, wide_declaration.definition_key)],
                ),
                (
                    "runtime-global-load-order",
                    derived_declaration,
                    [(load_node.definition_offset, later_declaration.definition_key)],
                ),
                (
                    "runtime-dependency-forward-mutable",
                    derived_declaration,
                    [(dependency_offset, later_declaration.definition_key)],
                ),
            )
            for label, declaration, patches in malformed_cases:
                dump_text = render_patch(declaration, patches)
                if dump_text is None:
                    print(
                        f"formal-differential self-test: cannot render {label} record",
                        file=sys.stderr,
                    )
                    return 1
                if reject_both_decoders(label, dump_text) != 0:
                    return 1
        for filename in (
            "differential-readonly-globals.json",
            "differential-global-projections.json",
            "differential-dynamic-globals.json",
        ):
            path = self.expected_dir / filename
            try:
                contract = json.loads(path.read_bytes().decode("ascii"))["coverage"]
            except (OSError, UnicodeDecodeError, json.JSONDecodeError, KeyError) as error:
                print(
                    f"formal-differential self-test: cannot load {filename}: {error}",
                    file=sys.stderr,
                )
                return 1
            if coverage.validate_contract_shape(contract, requires_module_globals=True):
                print(
                    f"formal-differential self-test: {filename} global contract is invalid",
                    file=sys.stderr,
                )
                return 1
            for field in coverage.GLOBAL_COVERAGE_REQUIRED_KEYS:
                if field not in contract:
                    print(
                        f"formal-differential self-test: {filename} lacks {field}",
                        file=sys.stderr,
                    )
                    return 1
                mutated_contract = dict(contract)
                del mutated_contract[field]
                if not coverage.validate_contract_shape(
                    mutated_contract, requires_module_globals=True
                ):
                    print(
                        f"formal-differential self-test: {filename} accepted missing {field}",
                        file=sys.stderr,
                    )
                    return 1
                result = coverage.check_coverage(
                    TraceEvents(), mutated_contract, requires_module_globals=True
                )
                if result.ok:
                    print(
                        f"formal-differential self-test: coverage accepted missing {field}",
                        file=sys.stderr,
                    )
                    return 1
                print(f"negative self-test: {filename} missing {field}: rejected")

        def compile_corpus(filename: str, case_dir: Path) -> Optional[tuple[Module, bytes]]:
            source_dir = case_dir / "src"
            source_dir.mkdir(parents=True, exist_ok=True)
            corpus_bytes = (self.corpus_dir / filename).read_bytes()
            (source_dir / "main.zom").write_bytes(corpus_bytes)
            (case_dir / "Zom.toml").write_text(
                '[package]\nname = "oracle"\nversion = "0.1.0"\nedition = "2026"\n\n'
                '[[bin]]\nname = "oracle"\npath = "src/main.zom"\n',
                encoding="ascii",
            )
            compile_command = [
                str(zomc),
                "compile",
                "--manifest-path",
                str(case_dir / "Zom.toml"),
                "--package",
                "oracle",
                "--bin",
                "oracle",
                "--emit=mir",
            ]
            compiled = subprocess.run(
                compile_command,
                cwd=case_dir,
                capture_output=True,
                timeout=60,
                check=False,
            )
            if compiled.returncode != 0 or not compiled.stdout:
                print(
                    f"formal-differential self-test: failed to compile {filename}",
                    file=sys.stderr,
                )
                return None
            try:
                decoded = built_mir.decode_dump(compiled.stdout.decode("ascii"))
            except (UnicodeDecodeError, DecodeError) as error:
                print(
                    f"formal-differential self-test: {filename} decode failed: {error}",
                    file=sys.stderr,
                )
                return None
            return decoded, corpus_bytes

        curated_cases = (
            ("differential-readonly-globals.zom", "differential-readonly-globals.json"),
            ("differential-global-projections.zom", "differential-global-projections.json"),
            ("differential-global-dependencies.zom", "differential-global-dependencies.json"),
            ("differential-dynamic-globals.zom", "differential-dynamic-globals.json"),
        )
        curated_modules: dict[str, tuple[Module, bytes, TraceEvents, dict]] = {}
        for corpus_name, expected_name in curated_cases:
            compiled_case = compile_corpus(corpus_name, root / f"curated-{corpus_name}")
            if compiled_case is None:
                return 1
            curated_module, curated_source = compiled_case
            try:
                _, curated_events = machine.Machine(
                    curated_module, curated_source, bounds
                ).run()
            except (UnsupportedModel, DecodeError) as error:
                print(
                    f"formal-differential self-test: {corpus_name} reference run failed: {error}",
                    file=sys.stderr,
                )
                return 1
            expected_path = self.expected_dir / expected_name
            curated_contract = json.loads(expected_path.read_bytes().decode("ascii"))["coverage"]
            curated_usage = coverage.derive_global_usage(curated_module)
            curated_result = coverage.check_coverage(
                curated_events,
                curated_contract,
                requires_module_globals=True,
                global_usage=curated_usage,
                manifest_declares_globals=True,
            )
            if not curated_result.ok:
                print(
                    "formal-differential self-test: curated global contract failed: "
                    + "; ".join(curated_result.failures),
                    file=sys.stderr,
                )
                return 1
            curated_modules[corpus_name] = (
                curated_module,
                curated_source,
                curated_events,
                curated_contract,
            )
            print(f"positive self-test: {corpus_name}: global coverage contract passes")

        dynamic_module, dynamic_source, dynamic_events, dynamic_contract = (
            curated_modules["differential-dynamic-globals.zom"]
        )
        dynamic_usage = coverage.derive_global_usage(dynamic_module)
        if dynamic_usage.dynamic_action_count <= 0:
            print(
                "formal-differential self-test: dynamic globals usage has no actions",
                file=sys.stderr,
            )
            return 1
        if dynamic_events.initialization_action_count != dynamic_usage.dynamic_action_count:
            print(
                "formal-differential self-test: initialization action count disagrees with MIR",
                file=sys.stderr,
            )
            return 1
        if dynamic_events.global_store_count != dynamic_usage.dynamic_action_count:
            print(
                "formal-differential self-test: global store count disagrees with MIR",
                file=sys.stderr,
            )
            return 1
        if "global-store" not in dynamic_events.runtime_operations:
            print(
                "formal-differential self-test: dynamic globals did not observe global-store",
                file=sys.stderr,
            )
            return 1
        vacuous_dynamic = dict(dynamic_contract)
        vacuous_dynamic["min_global_stores"] = 0
        vacuous_errors = coverage.validate_contract_shape(
            vacuous_dynamic,
            requires_module_globals=True,
            global_usage=dynamic_usage,
            events=dynamic_events,
        )
        if not vacuous_errors:
            print(
                "formal-differential self-test: vacuous zero global store minimum was accepted",
                file=sys.stderr,
            )
            return 1
        missing_dynamic = dict(dynamic_contract)
        del missing_dynamic["min_initialization_actions"]
        missing_errors = coverage.validate_contract_shape(
            missing_dynamic,
            requires_module_globals=True,
            global_usage=dynamic_usage,
            events=dynamic_events,
        )
        if not missing_errors:
            print(
                "formal-differential self-test: missing initialization action minimum was accepted",
                file=sys.stderr,
            )
            return 1
        print("negative self-test: dynamic global coverage minima: rejected")
        cross_dependency = copy.deepcopy(dynamic_module)
        dynamic_declarations = [
            declaration
            for declaration in cross_dependency.globals
            if declaration.runtime_initialized and declaration.constant is None
        ]
        if len(dynamic_declarations) < 2:
            print(
                "formal-differential self-test: dynamic fixture lacks two dynamic globals",
                file=sys.stderr,
            )
            return 1
        dynamic_declarations[0].runtime_dependencies.append(b"\xab" * 32)
        try:
            machine.Machine(cross_dependency, dynamic_source, bounds)
        except (DecodeError, UnsupportedModel) as error:
            if (
                "cross-module runtime initializer dependency" not in str(error)
                and "runtime initializer dependency is not a declared module global"
                not in str(error)
            ):
                print(
                    f"formal-differential self-test: cross-module dependency wrong error: {error}",
                    file=sys.stderr,
                )
                return 1
            print(f"negative self-test: runtime-cross-module-dependency: {error}")
        else:
            print(
                "formal-differential self-test: cross-module runtime dependency did not fail closed",
                file=sys.stderr,
            )
            return 1
        forward_dependency = copy.deepcopy(dynamic_module)
        forward_declarations = [
            declaration
            for declaration in forward_dependency.globals
            if declaration.runtime_initialized and declaration.constant is None
        ]
        forward_declarations[0].runtime_dependencies.append(
            forward_declarations[1].definition_key
        )
        try:
            machine.Machine(forward_dependency, dynamic_source, bounds)
        except DecodeError as error:
            if "does not precede" not in str(error):
                print(
                    f"formal-differential self-test: forward dependency wrong error: {error}",
                    file=sys.stderr,
                )
                return 1
            print(f"negative self-test: runtime-forward-dependency: {error}")
        else:
            print(
                "formal-differential self-test: forward runtime dependency did not fail closed",
                file=sys.stderr,
            )
            return 1
        cross_load = copy.deepcopy(dynamic_module)
        for declaration in cross_load.globals:
            if not declaration.runtime_initialized:
                continue
            for operation in declaration.runtime_operations:
                if operation.kind == "global-load":
                    operation.definition = b"\xcd" * 32
                    break
            else:
                continue
            break
        try:
            machine.Machine(cross_load, dynamic_source, bounds)
        except (DecodeError, UnsupportedModel) as error:
            if (
                "cross-module runtime initializer global-load" not in str(error)
                and "runtime global-load target is not a declared module global"
                not in str(error)
            ):
                print(
                    f"formal-differential self-test: cross-module load wrong error: {error}",
                    file=sys.stderr,
                )
                return 1
            print(f"negative self-test: runtime-cross-module-load: {error}")
        else:
            print(
                "formal-differential self-test: cross-module runtime global-load did not fail closed",
                file=sys.stderr,
            )
            return 1

        readonly_module, readonly_source, readonly_events, readonly_contract = (
            curated_modules["differential-readonly-globals.zom"]
        )
        readonly_usage = coverage.derive_global_usage(readonly_module)

        coordinated = copy.deepcopy(readonly_contract)
        for field in coverage.GLOBAL_COVERAGE_REQUIRED_KEYS:
            coordinated.pop(field, None)
        coordinated["required_rvalues"] = [
            item
            for item in coordinated["required_rvalues"]
            if item not in ("global_load", "global_addr")
        ]
        coordinated_result = coverage.check_coverage(
            readonly_events,
            coordinated,
            requires_module_globals=False,
            global_usage=readonly_usage,
            manifest_declares_globals=False,
        )
        if coordinated_result.ok:
            print(
                "formal-differential self-test: coordinated manifest/contract tampering "
                "was accepted",
                file=sys.stderr,
            )
            return 1
        coordinated_errors = "\n".join(coordinated_result.failures)
        for required_fragment in (
            "module_globals",
            "min_global_loads",
            "min_global_address_takes",
            "min_zero_sized_global_address_takes",
            "min_global_dependencies",
            "required_global_kinds",
            "global_load",
            "global_addr",
        ):
            if required_fragment not in coordinated_errors:
                print(
                    "formal-differential self-test: tampered global contract missing "
                    f"failure anchor {required_fragment}",
                    file=sys.stderr,
                )
                return 1
        print("negative self-test: coordinated global coverage tampering: rejected")

        vacuous = copy.deepcopy(readonly_contract)
        for field in (
            "min_global_loads",
            "min_global_address_takes",
            "min_zero_sized_global_address_takes",
        ):
            vacuous[field] = 0
        vacuous_result = coverage.check_coverage(
            readonly_events,
            vacuous,
            requires_module_globals=True,
            global_usage=readonly_usage,
            manifest_declares_globals=True,
        )
        if vacuous_result.ok:
            print(
                "formal-differential self-test: vacuous zero global minima were accepted",
                file=sys.stderr,
            )
            return 1
        vacuous_errors = "\n".join(vacuous_result.failures)
        for required_fragment in (
            "min_global_loads",
            "min_global_address_takes",
            "min_zero_sized_global_address_takes",
        ):
            if required_fragment not in vacuous_errors:
                print(
                    "formal-differential self-test: vacuous minimum did not flag "
                    f"{required_fragment}",
                    file=sys.stderr,
                )
                return 1
        print("negative self-test: vacuous zero global minima: rejected")

        undeclared_usage = coverage.GlobalUsage(global_count=0, global_load_count=0,
                                                global_address_count=0, rvalue_kinds=())
        manifest_mismatch = coverage.check_coverage(
            TraceEvents(),
            readonly_contract,
            requires_module_globals=True,
            global_usage=undeclared_usage,
            manifest_declares_globals=True,
        )
        if manifest_mismatch.ok or "module globals" not in "\n".join(manifest_mismatch.failures):
            print(
                "formal-differential self-test: manifest true without MIR globals was accepted",
                file=sys.stderr,
            )
            return 1
        print("negative self-test: manifest global declaration mismatch: rejected")

        ordinal_declaration = module.globals[0]
        if ordinal_declaration.source_ordinal_offset is None:
            print(
                "formal-differential self-test: global ordinal offset unavailable",
                file=sys.stderr,
            )
            return 1
        ordinal_lines = list(module.dump_lines)
        ordinal_record = bytearray(ordinal_declaration.record_bytes)
        ordinal_offset = ordinal_declaration.source_ordinal_offset
        ordinal_record[ordinal_offset : ordinal_offset + 4] = (999).to_bytes(4, "big")
        ordinal_lines[ordinal_declaration.hex_line_index or 0] = bytes(ordinal_record).hex()
        ordinal_dump = built_mir.render_dump_from_lines(ordinal_lines)
        try:
            built_mir.decode_dump(ordinal_dump)
        except DecodeError:
            print("negative self-test: global-source-ordinal-non-dense: rejected")
        else:
            print(
                "formal-differential self-test: non-dense source ordinal accepted by decoder",
                file=sys.stderr,
            )
            return 1
        ordinal_dump_path = root / "ordinal-999.mir"
        ordinal_dump_path.write_text(ordinal_dump, encoding="ascii")
        ordinal_decoder_proc = subprocess.run(
            [
                sys.executable,
                str(self.official_decoder),
                str(ordinal_dump_path),
                str(root / "src" / "main.zom"),
            ],
            capture_output=True,
            timeout=60,
            check=False,
        )
        if ordinal_decoder_proc.returncode == 0:
            print(
                "formal-differential self-test: official decoder accepted ordinal 999",
                file=sys.stderr,
            )
            return 1
        print("negative self-test: official-decoder-source-ordinal: rejected")
        ordinal_machine_module = copy.deepcopy(module)
        ordinal_machine_module.globals[0].source_ordinal = 999
        try:
            machine.Machine(ordinal_machine_module, source_bytes, bounds)
        except DecodeError:
            print("negative self-test: machine-source-ordinal: rejected")
        else:
            print(
                "formal-differential self-test: machine accepted non-dense source ordinal",
                file=sys.stderr,
            )
            return 1

        dependency_declaration = module.globals[0]
        if dependency_declaration.dependencies_offset is None:
            print(
                "formal-differential self-test: dependency offset unavailable",
                file=sys.stderr,
            )
            return 1
        dependency_hex_index = dependency_declaration.hex_line_index or 0
        dependency_header_index = dependency_hex_index - 1
        dependency_header = re.fullmatch(
            r"--- global ([0-9]+) bytes ([1-9][0-9]*) ---",
            module.dump_lines[dependency_header_index],
        )
        if dependency_header is None:
            print(
                "formal-differential self-test: invalid global header while injecting dependency",
                file=sys.stderr,
            )
            return 1

        def decode_corrupted_dependency_dump(
            label: str, record_bytes: bytes
        ) -> tuple[bool, bool]:
            lines = list(module.dump_lines)
            lines[dependency_hex_index] = record_bytes.hex()
            lines[dependency_header_index] = (
                f"--- global {dependency_header.group(1)} bytes {len(record_bytes)} ---"
            )
            corrupted_dump = built_mir.render_dump_from_lines(lines)
            independent_rejected = False
            try:
                built_mir.decode_dump(corrupted_dump)
            except DecodeError:
                independent_rejected = True
            if not independent_rejected:
                print(
                    f"formal-differential self-test: decoder accepted {label} dependency",
                    file=sys.stderr,
                )
                return False, False
            corrupted_path = root / f"{label}-dependency.mir"
            corrupted_path.write_text(corrupted_dump, encoding="ascii")
            official_proc = subprocess.run(
                [
                    sys.executable,
                    str(self.official_decoder),
                    str(corrupted_path),
                    str(root / "src" / "main.zom"),
                ],
                capture_output=True,
                timeout=60,
                check=False,
            )
            if official_proc.returncode == 0:
                print(
                    f"formal-differential self-test: official decoder accepted {label} dependency",
                    file=sys.stderr,
                )
                return False, False
            print(f"negative self-test: {label}-global-dependency: rejected")
            return True, True

        dependency_offset = dependency_declaration.dependencies_offset
        original_count = int.from_bytes(
            dependency_declaration.record_bytes[dependency_offset : dependency_offset + 8],
            "big",
        )
        if original_count != 0:
            print(
                "formal-differential self-test: fixture global already has dependencies",
                file=sys.stderr,
            )
            return 1
        base_record = bytearray(dependency_declaration.record_bytes)
        base_record[dependency_offset : dependency_offset + 8] = (1).to_bytes(8, "big")

        # Self-reference dependency.
        self_dependency_frame = (
            (32).to_bytes(8, "big")
            + dependency_declaration.definition_key
            + b"\x22" * 32
        )
        self_record = bytearray(base_record[: dependency_offset + 8])
        self_record.extend(self_dependency_frame)
        self_record.extend(dependency_declaration.record_bytes[dependency_offset + 8 :])
        ok, _ = decode_corrupted_dependency_dump("self-reference", bytes(self_record))
        if not ok:
            return 1
        self_machine_module = copy.deepcopy(module)
        self_machine_module.globals[0].dependencies.append(
            built_mir.GlobalDependency(
                dependency_declaration.definition_key, b"\x22" * 32
            )
        )
        try:
            machine.Machine(self_machine_module, source_bytes, bounds)
        except DecodeError as error:
            if "self" not in str(error):
                print(
                    f"formal-differential self-test: self dependency wrong error: {error}",
                    file=sys.stderr,
                )
                return 1
            print("negative self-test: machine-self-dependency: rejected")
        else:
            print(
                "formal-differential self-test: machine accepted self dependency",
                file=sys.stderr,
            )
            return 1

        # Truncated dependency frame (count claims one dependency without bytes).
        truncated_record = bytearray(dependency_declaration.record_bytes)
        truncated_record[dependency_offset : dependency_offset + 8] = (1).to_bytes(8, "big")
        ok, _ = decode_corrupted_dependency_dump("truncated-out-of-bounds", bytes(truncated_record))
        if not ok:
            return 1

        # Dependency key frame must be exactly 32 bytes.
        short_key_record = bytearray(base_record[: dependency_offset + 8])
        short_key_record.extend((31).to_bytes(8, "big") + b"\x11" * 31 + b"\x22" * 32)
        short_key_record.extend(dependency_declaration.record_bytes[dependency_offset + 8 :])
        ok, _ = decode_corrupted_dependency_dump("short-key", bytes(short_key_record))
        if not ok:
            return 1

        # Duplicate dependency keys.
        duplicate_record = bytearray(base_record[: dependency_offset + 8])
        duplicate_record[dependency_offset : dependency_offset + 8] = (2).to_bytes(8, "big")
        duplicate_frame = (
            (32).to_bytes(8, "big") + b"\x33" * 32 + b"\x44" * 32
        )
        duplicate_record.extend(duplicate_frame)
        duplicate_record.extend(duplicate_frame)
        duplicate_record.extend(dependency_declaration.record_bytes[dependency_offset + 8 :])
        ok, _ = decode_corrupted_dependency_dump("duplicate", bytes(duplicate_record))
        if not ok:
            return 1

        dependency_machine_module = copy.deepcopy(module)
        dependency_machine_module.globals[0].dependencies.append(
            built_mir.GlobalDependency(b"\x11" * 32, b"\x22" * 32)
        )
        try:
            machine.Machine(dependency_machine_module, source_bytes, bounds)
        except UnsupportedModel as error:
            if "dependencies" not in str(error):
                print(
                    f"formal-differential self-test: dependency rejection wrong reason: {error}",
                    file=sys.stderr,
                )
                return 1
            print("negative self-test: machine-unknown-dependency: rejected")
        else:
            print(
                "formal-differential self-test: machine accepted an unknown dependency",
                file=sys.stderr,
            )
            return 1

        dependency_module, dependency_source, dependency_events, dependency_contract = (
            curated_modules["differential-global-dependencies.zom"]
        )
        dependency_usage = coverage.derive_global_usage(dependency_module)
        if dependency_usage.global_dependency_count <= 0:
            print(
                "formal-differential self-test: dependency corpus has no MIR dependencies",
                file=sys.stderr,
            )
            return 1
        if dependency_events.global_dependency_count != dependency_usage.global_dependency_count:
            print(
                "formal-differential self-test: dependency event count disagrees with MIR",
                file=sys.stderr,
            )
            return 1
        vacuous_dependency_contract = copy.deepcopy(dependency_contract)
        vacuous_dependency_contract["min_global_dependencies"] = 0
        vacuous_dependency_result = coverage.check_coverage(
            dependency_events,
            vacuous_dependency_contract,
            requires_module_globals=True,
            global_usage=dependency_usage,
            manifest_declares_globals=True,
        )
        if vacuous_dependency_result.ok:
            print(
                "formal-differential self-test: vacuous zero global dependency minimum "
                "was accepted",
                file=sys.stderr,
            )
            return 1
        print("negative self-test: vacuous zero global dependency minimum: rejected")
        print(
            f"positive self-test: global dependency coverage observed "
            f"{dependency_usage.global_dependency_count} dependency edge(s)"
        )

        plan_header_index = None
        for line_index, line in enumerate(module.dump_lines):
            if built_mir._PLAN_HEADER.fullmatch(line) is not None:
                plan_header_index = line_index
                break
        if plan_header_index is None or plan_header_index + 1 >= len(module.dump_lines):
            print(
                "formal-differential self-test: fixture lacks initialization plan section",
                file=sys.stderr,
            )
            return 1
        original_plan = bytes.fromhex(module.dump_lines[plan_header_index + 1])
        if not original_plan.startswith(b"zom.mir-initialization-plan\x00"):
            print(
                "formal-differential self-test: fixture plan domain is invalid",
                file=sys.stderr,
            )
            return 1

        def decode_corrupted_plan_dump(label: str, payload: bytes) -> bool:
            lines = list(module.dump_lines)
            lines[plan_header_index + 1] = payload.hex()
            corrupted_dump = built_mir.render_dump_from_lines(lines)
            try:
                built_mir.decode_dump(corrupted_dump)
            except DecodeError:
                pass
            else:
                print(
                    f"formal-differential self-test: decoder accepted {label} initialization plan",
                    file=sys.stderr,
                )
                return False
            corrupted_path = root / f"{label}-plan.mir"
            corrupted_path.write_text(corrupted_dump, encoding="ascii")
            official_proc = subprocess.run(
                [
                    sys.executable,
                    str(self.official_decoder),
                    str(corrupted_path),
                    str(root / "src" / "main.zom"),
                ],
                capture_output=True,
                timeout=60,
                check=False,
            )
            if official_proc.returncode == 0:
                print(
                    f"formal-differential self-test: official decoder accepted {label} initialization plan",
                    file=sys.stderr,
                )
                return False
            print(f"negative self-test: {label}-initialization-plan: rejected")
            return True

        bad_domain = bytearray(original_plan)
        bad_domain[len(b"zom.mir-initialization-plan\x00") - 1] = 0x01
        if not decode_corrupted_plan_dump("invalid-domain", bytes(bad_domain)):
            return 1
        domain_length = len(b"zom.mir-initialization-plan\x00")
        crate_length = int.from_bytes(
            original_plan[domain_length : domain_length + 8], "big"
        )
        module_count_offset = domain_length + 8 + crate_length
        if module_count_offset + 8 > len(original_plan):
            print(
                "formal-differential self-test: plan crate key frame is truncated",
                file=sys.stderr,
            )
            return 1
        empty_modules = bytearray(original_plan)
        empty_modules[module_count_offset : module_count_offset + 8] = (0).to_bytes(8, "big")
        if not decode_corrupted_plan_dump("empty-modules", bytes(empty_modules)):
            return 1

        print(
            "negative self-test OK: writable, dynamic-initializer, cross-module and forward "
            "runtime dependencies, multi-module, dynamic global coverage anchors, global "
            "coverage anchors, dense ordinals, malformed dependencies, malformed initialization "
            "plans, and missing or non-dynamic global coverage contracts fail closed"
        )
        return 0

    def check_tools(self) -> tuple[Optional[dict], int]:
        python_info = {
            "executable": sys.executable,
            "release": platform_python_version(),
        }
        zomc_env = os.environ.get("ZOMC_BIN", "")
        if not zomc_env:
            print("formal-differential: ZOMC_BIN is not set", file=sys.stderr)
            return None, 2
        zomc = Path(zomc_env)
        if not zomc.is_file():
            print(f"formal-differential: ZOMC_BIN does not exist: {zomc_env}", file=sys.stderr)
            return None, 2
        if not os.access(zomc, os.X_OK):
            print(
                f"formal-differential: ZOMC_BIN is not executable: {zomc_env}", file=sys.stderr
            )
            return None, 2
        try:
            help_proc = subprocess.run(
                [str(zomc), "--help"],
                capture_output=True,
                text=True,
                timeout=30,
                stdin=subprocess.DEVNULL,
            )
        except (OSError, subprocess.TimeoutExpired) as error:
            print(f"formal-differential: ZOMC_BIN --help failed: {error}", file=sys.stderr)
            return None, 2
        if help_proc.returncode != 0 or "compile" not in (help_proc.stdout + help_proc.stderr):
            print("formal-differential: ZOMC_BIN is not a usable zomc compiler", file=sys.stderr)
            return None, 2
        try:
            version_proc = subprocess.run(
                [str(zomc), "--version"],
                capture_output=True,
                text=True,
                timeout=30,
                stdin=subprocess.DEVNULL,
            )
            version_output = (version_proc.stdout + version_proc.stderr).strip()
        except (OSError, subprocess.TimeoutExpired):
            version_output = ""

        asset_dir_env = os.environ.get("ZOM_RUNTIME_ASSET_DIR", "")
        if asset_dir_env.strip():
            asset_dir = Path(os.path.realpath(os.path.abspath(asset_dir_env)))
        else:
            zomc_real = Path(os.path.realpath(str(zomc)))
            asset_dir = Path(os.path.realpath(str(zomc_real.parent / ".." / "lib" / "zom" / "runtime")))
        if not asset_dir.is_dir():
            print(
                f"formal-differential: runtime asset directory is missing: {asset_dir}",
                file=sys.stderr,
            )
            return None, 2
        entry_obj = asset_dir / "entry.o"
        runtime_archive = asset_dir / "libruntime.a"
        for asset, label in ((entry_obj, "entry.o"), (runtime_archive, "libruntime.a")):
            if not asset.is_file() or asset.stat().st_size == 0:
                print(
                    f"formal-differential: runtime asset is missing or empty: {label} "
                    f"in {asset_dir}",
                    file=sys.stderr,
                )
                return None, 2

        cc_env = os.environ.get("CC", "")
        cc_candidates = [cc_env] if cc_env else ["cc"]
        cc_path = None
        for candidate in cc_candidates:
            if not candidate:
                continue
            resolved = shutil.which(candidate) or candidate
            path = Path(resolved)
            if path.is_file() and os.access(path, os.X_OK):
                cc_path = path
                break
        if cc_path is None:
            print("formal-differential: C compiler cc is unavailable", file=sys.stderr)
            return None, 2
        try:
            cc_version_proc = subprocess.run(
                [str(cc_path), "--version"],
                capture_output=True,
                text=True,
                timeout=30,
                stdin=subprocess.DEVNULL,
            )
            cc_version = (cc_version_proc.stdout + cc_version_proc.stderr).strip().splitlines()
            cc_release = cc_version[0] if cc_version else ""
        except (OSError, subprocess.TimeoutExpired) as error:
            print(f"formal-differential: cc --version failed: {error}", file=sys.stderr)
            return None, 2
        if not self.official_decoder.is_file():
            print(
                f"formal-differential: official decoder is missing: {self.official_decoder}",
                file=sys.stderr,
            )
            return None, 2
        try:
            zomc_sha = sha256_bytes(zomc.read_bytes())
            entry_sha = sha256_bytes(entry_obj.read_bytes())
            archive_sha = sha256_bytes(runtime_archive.read_bytes())
            decoder_sha = sha256_bytes(self.official_decoder.read_bytes())
        except OSError as error:
            print(f"formal-differential: cannot hash tool identity: {error}", file=sys.stderr)
            return None, 2
        tools = {
            "python": python_info,
            "cc": {
                "binary": str(cc_path),
                "release": cc_release,
                "sha256": sha256_bytes(cc_path.read_bytes()) if cc_path.is_file() else "",
            },
            "zomc": {
                "binary": str(zomc),
                "release": version_output,
                "sha256": zomc_sha,
            },
            "llvm": self._probe_llvm(),
            "official_decoder": {
                "file": self.official_decoder.name,
                "sha256": decoder_sha,
            },
            "runtime": {
                "entry_object": {"file": "entry.o", "sha256": entry_sha},
                "runtime_archive": {"file": "libruntime.a", "sha256": archive_sha},
            },
        }
        return (
            {
                "tools": tools,
                "zomc": zomc,
                "cc": cc_path,
                "entry_obj": entry_obj,
                "runtime_archive": runtime_archive,
            },
            0,
        )

    # ------------------------------------------------------------------
    # Run pipeline
    # ------------------------------------------------------------------
    def run_command(self, args: list[str]) -> int:
        tier_name = ""
        harness_filter = ""
        mutation_requested = False
        index = 0
        while index < len(args):
            argument = args[index]
            if argument == "--tier" and index + 1 < len(args):
                tier_name = args[index + 1]
                index += 2
            elif argument.startswith("--tier="):
                tier_name = argument.split("=", 1)[1]
                index += 1
            elif argument == "--harness" and index + 1 < len(args):
                harness_filter = args[index + 1]
                index += 2
            elif argument.startswith("--harness="):
                harness_filter = argument.split("=", 1)[1]
                index += 1
            elif argument == "--mutation":
                mutation_requested = True
                index += 1
            else:
                print(f"formal-differential: unknown option: {argument}", file=sys.stderr)
                usage()
                return 2
        if tier_name not in ("tier0", "tier1"):
            print("formal-differential: --tier must be tier0 or tier1", file=sys.stderr)
            return 2

        manifest_rc = self.verify_manifest()
        if manifest_rc != 0:
            return 2
        data = load_manifest(self.manifest_path)

        tools_result, tools_rc = self.check_tools()
        if tools_rc != 0 or tools_result is None:
            return 2

        harnesses = data.get("differential_harnesses", [])
        if harness_filter:
            harnesses = [item for item in harnesses if item.get("id") == harness_filter]
            if not harnesses:
                print(
                    f"formal-differential: unknown harness: {harness_filter}",
                    file=sys.stderr,
                )
                return 2
        selected = [
            item for item in harnesses if tier_name in item.get("tiers", [])
        ]
        if not selected:
            print(
                f"formal-differential: no harnesses selected for {tier_name}",
                file=sys.stderr,
            )
            return 2

        output_env = os.environ.get("ZOM_FORMAL_OUTPUT_DIR", "")
        if not output_env.strip():
            print("formal-differential: ZOM_FORMAL_OUTPUT_DIR is not set", file=sys.stderr)
            return 2
        output_dir = Path(os.path.realpath(os.path.abspath(output_env)))
        try:
            output_dir.relative_to(self.repo_root)
            print(
                "formal-differential: ZOM_FORMAL_OUTPUT_DIR must be outside the repository",
                file=sys.stderr,
            )
            return 2
        except ValueError:
            pass
        if output_dir.exists() and not output_dir.is_dir():
            print(
                f"formal-differential: ZOM_FORMAL_OUTPUT_DIR is not a directory: {output_dir}",
                file=sys.stderr,
            )
            return 2
        try:
            (output_dir / "logs").mkdir(parents=True, exist_ok=True)
        except OSError as error:
            print(
                f"formal-differential: cannot create ZOM_FORMAL_OUTPUT_DIR: {error}",
                file=sys.stderr,
            )
            return 2

        mutations_by_id = {
            entry.get("id"): entry for entry in data.get("differential_mutations", [])
        }
        mutation_specs: dict[str, dict] = {}
        for mid, entry in mutations_by_id.items():
            spec_path = self.mutation_dir / entry["spec"]
            mutation_specs[mid] = json.loads(spec_path.read_bytes().decode("ascii"))

        run_start = time.time()
        started_utc = time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())
        overall_failed = False
        harness_records: list[dict] = []
        for harness in selected:
            record = self._run_harness(
                harness,
                tier_name,
                output_dir,
                tools_result,
                mutation_requested,
                mutation_specs,
                mutations_by_id,
            )
            harness_records.append(record)
            if record["status"] != "passed":
                overall_failed = True

        duration_seconds = round(time.time() - run_start, 3)
        statuses = [record["status"] for record in harness_records]
        if not overall_failed:
            final_status = "passed"
        elif any(status in ("failed", "error") for status in statuses):
            final_status = "failed"
        elif any(status == "unknown" for status in statuses):
            final_status = "unknown"
        else:
            final_status = "failed"
        mutation_totals = {"killed": 0, "survived": 0, "error": 0}
        for record in harness_records:
            for mutation_record in record.get("mutations", []):
                status = mutation_record.get("status")
                if status in mutation_totals:
                    mutation_totals[status] += 1
        receipt = {
            "contract": "zom-assurance-run",
            "status": final_status,
            "tier": tier_name,
            "layer": "Layer 3b",
            "stage": "Stage 2b",
            "mutation_requested": mutation_requested,
            "started_utc": started_utc,
            "duration_seconds": duration_seconds,
            "manifest_sha256": sha256_bytes(self.manifest_path.read_bytes()),
            "rfc0067_level4_binding": "OPEN",
            "tools": tools_result["tools"],
            "tcb": {
                "summary": TCB_SUMMARY,
                "integer_overflow_policy": "OPEN: signed overflow is not a frozen language contract; reference model fails closed",
                "unsupported_boundaries": [
                    "nontrivial user deinit and destructors (OPEN)",
                    "RFC 0070 dynamic initialization, writable globals, and multi-module input (OPEN)",
                ],
            },
            "bounds": {
                "per_harness": True,
                "fields": [
                    "max_steps",
                    "max_stack_depth",
                    "max_allocations",
                    "max_output_bytes",
                    "compile_timeout_seconds",
                    "run_timeout_seconds",
                ],
            },
            "repository": repository_identity(self.repo_root),
            "summary": {
                "harnesses": len(harness_records),
                "passed": sum(1 for item in harness_records if item["status"] == "passed"),
                "failed": sum(1 for item in harness_records if item["status"] == "failed"),
                "unknown": sum(1 for item in harness_records if item["status"] == "unknown"),
                "error": sum(1 for item in harness_records if item["status"] == "error"),
                "mutations_killed": mutation_totals["killed"],
                "mutations_survived": mutation_totals["survived"],
                "mutations_error": mutation_totals["error"],
            },
            "harnesses": harness_records,
        }
        receipt_path = output_dir / "assurance-run.json"
        receipt_path.write_text(
            json.dumps(receipt, indent=2, sort_keys=True, ensure_ascii=True) + "\n",
            encoding="ascii",
        )
        print(f"receipt: {receipt_path}")
        if overall_failed:
            print(
                "formal-differential: run FAILED "
                f"(harnesses={len(harness_records)}, "
                f"mutations_killed={mutation_totals['killed']}, "
                f"mutations_survived={mutation_totals['survived']}, "
                f"mutations_error={mutation_totals['error']}, "
                f"duration={duration_seconds}s)",
                file=sys.stderr,
            )
            return 1
        print(
            f"formal-differential: run passed (harnesses={len(harness_records)}, "
            f"mutations_killed={mutation_totals['killed']}, duration={duration_seconds}s)"
        )
        return 0

    def _run_harness(
        self,
        harness: dict,
        tier_name: str,
        output_dir: Path,
        tools_result: dict,
        mutation_requested: bool,
        mutation_specs: dict[str, dict],
        mutation_entries: dict[str, dict],
    ) -> dict:
        hid = harness["id"]
        harness_start = time.time()
        bounds_spec = harness["bounds"]
        bounds = machine.Bounds(
            max_steps=bounds_spec["max_steps"],
            max_stack_depth=bounds_spec["max_stack_depth"],
            max_allocations=bounds_spec["max_allocations"],
            max_output_bytes=bounds_spec["max_output_bytes"],
        )
        compile_timeout = bounds_spec["compile_timeout_seconds"]
        run_timeout = bounds_spec["run_timeout_seconds"]
        zomc = tools_result["zomc"]
        cc_bin = tools_result["cc"]
        entry_obj = tools_result["entry_obj"]
        runtime_archive = tools_result["runtime_archive"]
        logs_dir = output_dir / "logs"
        package_root = output_dir / "work" / hid / "package"
        source_dir = package_root / "src"
        source_dir.mkdir(parents=True, exist_ok=True)
        source_path = source_dir / "main.zom"
        corpus_path = self.corpus_dir / harness["harness"]
        shutil.copyfile(corpus_path, source_path)
        (package_root / "Zom.toml").write_text(
            '[package]\nname = "oracle"\nversion = "0.1.0"\nedition = "2026"\n\n'
            '[[bin]]\nname = "oracle"\npath = "src/main.zom"\n',
            encoding="ascii",
        )
        expected_path = self.expected_dir / harness["expected"]
        expected_data = json.loads(expected_path.read_bytes().decode("ascii"))
        source_bytes = source_path.read_bytes()
        record: dict[str, Any] = {
            "id": hid,
            "component": harness["component"],
            "source": harness["harness"],
            "tier": tier_name,
            "status": "failed",
            "duration_seconds": 0.0,
            "bounds": bounds_spec,
            "mir": None,
            "opt_level_evidence": {},
            "three_way": None,
            "coverage": None,
            "mutations": [],
        }
        errors: list[str] = []
        module: Optional[Module] = None
        baseline_interpreter_outcome: Optional[Outcome] = None
        baseline_events: Optional[TraceEvents] = None

        mir_log = logs_dir / f"{hid}-{tier_name}-compile-mir.log"
        dump_path = output_dir / "work" / hid / "module.mir"
        command = [
            str(zomc),
            "compile",
            "--manifest-path",
            str(package_root / "Zom.toml"),
            "--package",
            "oracle",
            "--bin",
            "oracle",
            "--emit=mir",
        ]
        proc = run_process(command, package_root, compile_timeout)
        if isinstance(proc, str):
            mir_log.write_text(proc + "\n", encoding="ascii", errors="replace")
            record["status"] = "failed"
            record["error"] = f"MIR compile invocation failed: {proc}"
            record["duration_seconds"] = round(time.time() - harness_start, 3)
            print(f"formal-differential: {hid} {tier_name}: {record['error']}", file=sys.stderr)
            return record
        combined = (proc.stdout + proc.stderr).decode("utf-8", errors="replace")
        mir_log.write_text(combined, encoding="ascii", errors="replace")
        if proc.returncode != 0:
            record["status"] = "failed"
            record["error"] = f"zomc --emit=mir exited {proc.returncode}"
            record["duration_seconds"] = round(time.time() - harness_start, 3)
            print(f"formal-differential: {hid} {tier_name}: {record['error']}", file=sys.stderr)
            return record
        try:
            dump_text = proc.stdout.decode("ascii")
        except UnicodeDecodeError:
            record["status"] = "error"
            record["error"] = "zomc --emit=mir output is not ASCII"
            record["duration_seconds"] = round(time.time() - harness_start, 3)
            print(f"formal-differential: {hid} {tier_name}: {record['error']}", file=sys.stderr)
            return record
        if not dump_text.strip():
            record["status"] = "error"
            record["error"] = "zomc --emit=mir produced an empty dump"
            record["duration_seconds"] = round(time.time() - harness_start, 3)
            print(f"formal-differential: {hid} {tier_name}: {record['error']}", file=sys.stderr)
            return record
        dump_path.write_text(dump_text, encoding="ascii")
        try:
            module = built_mir.decode_dump(dump_text)
        except DecodeError as error:
            record["status"] = "error"
            record["error"] = f"Built MIR decode failed: {error}"
            record["duration_seconds"] = round(time.time() - harness_start, 3)
            print(f"formal-differential: {hid} {tier_name}: {record['error']}", file=sys.stderr)
            return record
        record["mir"] = {
            "sha256": module.revision,
            "revision": module.revision,
            "functions": len(module.functions),
            "types": len(module.types),
            "modules": module.module_count,
            "instances": len(module.instances),
            "dump_sha256": sha256_bytes(dump_text.encode("ascii")),
        }
        try:
            reference = machine.Machine(module, source_bytes, bounds)
            interpreter_outcome, events = reference.run()
            baseline_interpreter_outcome = interpreter_outcome
            baseline_events = events
        except UnsupportedModel as error:
            record["status"] = "unknown"
            record["error"] = str(error)
            record["duration_seconds"] = round(time.time() - harness_start, 3)
            print(
                f"formal-differential: {hid} {tier_name}: unknown ({record['error']})",
                file=sys.stderr,
            )
            return record
        except BoundExhausted as error:
            record["status"] = "unknown"
            record["error"] = str(error)
            record["duration_seconds"] = round(time.time() - harness_start, 3)
            print(
                f"formal-differential: {hid} {tier_name}: unknown ({record['error']})",
                file=sys.stderr,
            )
            return record
        except TrapUB as error:
            record["status"] = "failed"
            record["error"] = str(error)
            record["duration_seconds"] = round(time.time() - harness_start, 3)
            print(f"formal-differential: {hid} {tier_name}: {record['error']}", file=sys.stderr)
            return record
        except DecodeError as error:
            record["status"] = "error"
            record["error"] = f"MIR semantic resolution failed: {error}"
            record["duration_seconds"] = round(time.time() - harness_start, 3)
            print(f"formal-differential: {hid} {tier_name}: {record['error']}", file=sys.stderr)
            return record

        native_outcomes: dict[str, Outcome] = {}
        opt_evidence: dict[str, dict] = {}
        for opt in ("-O0", "-O2"):
            object_path = output_dir / "work" / hid / f"package{opt}.o"
            compile_log = logs_dir / f"{hid}-{tier_name}-compile-binary{opt}.log"
            command = [
                str(zomc),
                "compile",
                "--manifest-path",
                str(package_root / "Zom.toml"),
                "--package",
                "oracle",
                "--bin",
                "oracle",
                "--emit=binary",
                opt,
                "-o",
                str(object_path),
            ]
            proc = run_process(command, package_root, compile_timeout)
            if isinstance(proc, str):
                compile_log.write_text(proc + "\n", encoding="ascii", errors="replace")
                errors.append(f"binary{opt} compile invocation failed: {proc}")
                continue
            compile_log.write_text(
                (proc.stdout + proc.stderr).decode("utf-8", errors="replace"),
                encoding="ascii",
                errors="replace",
            )
            if proc.returncode != 0 or not object_path.is_file() or object_path.stat().st_size == 0:
                errors.append(f"zomc --emit=binary {opt} failed")
                continue
            ll_path = output_dir / "work" / hid / f"module{opt}.ll"
            ll_log = logs_dir / f"{hid}-{tier_name}-compile-ir{opt}.log"
            ir_command = [
                str(zomc),
                "compile",
                "--manifest-path",
                str(package_root / "Zom.toml"),
                "--package",
                "oracle",
                "--bin",
                "oracle",
                "--emit=llvm-ir",
                opt,
                "-o",
                str(ll_path),
            ]
            ir_proc = run_process(ir_command, package_root, compile_timeout)
            if isinstance(ir_proc, str):
                ll_log.write_text(ir_proc + "\n", encoding="ascii", errors="replace")
                errors.append(f"llvm-ir{opt} compile invocation failed: {ir_proc}")
                continue
            ll_log.write_text(
                (ir_proc.stdout + ir_proc.stderr).decode("utf-8", errors="replace"),
                encoding="ascii",
                errors="replace",
            )
            if ir_proc.returncode != 0 or not ll_path.is_file():
                errors.append(f"zomc --emit=llvm-ir {opt} failed")
                continue
            try:
                ll_text = ll_path.read_text(encoding="ascii", errors="strict")
            except (OSError, UnicodeDecodeError) as error:
                errors.append(f"llvm-ir {opt} is not readable ASCII: {error}")
                continue
            ok, reason = verify_opt_level_ir(ll_text, opt)
            opt_evidence[opt] = {
                "sha256": sha256_bytes(ll_text.encode("ascii")),
                "ok": ok,
                "reason": reason,
            }
            if not ok:
                errors.append(f"optimization level evidence failed for {opt}: {reason}")
                continue
            executable = output_dir / "work" / hid / f"oracle{opt}"
            link_command = [
                str(cc_bin),
                str(entry_obj),
                str(object_path),
                str(runtime_archive),
                "-o",
                str(executable),
            ]
            link_proc = run_process(link_command, package_root, compile_timeout)
            link_log = logs_dir / f"{hid}-{tier_name}-link{opt}.log"
            if isinstance(link_proc, str):
                link_log.write_text(link_proc + "\n", encoding="ascii", errors="replace")
                errors.append(f"native link{opt} invocation failed: {link_proc}")
                continue
            link_log.write_text(
                (link_proc.stdout + link_proc.stderr).decode("utf-8", errors="replace"),
                encoding="ascii",
                errors="replace",
            )
            if link_proc.returncode != 0 or not executable.is_file():
                errors.append(f"native link {opt} failed")
                continue
            try:
                native_outcomes[opt] = run_native(
                    executable, run_timeout, bounds.max_output_bytes
                )
            except BoundExhausted as error:
                record["opt_level_evidence"] = opt_evidence
                record["status"] = "unknown"
                record["error"] = f"native {opt} output bound exceeded: {error}"
                record["duration_seconds"] = round(time.time() - harness_start, 3)
                print(
                    f"formal-differential: {hid} {tier_name}: unknown ({record['error']})",
                    file=sys.stderr,
                )
                return record
            if native_outcomes[opt].exited is False and native_outcomes[opt].signal is not None:
                errors.append(f"native {opt} terminated by signal {native_outcomes[opt].signal}")
        record["opt_level_evidence"] = opt_evidence
        if len(opt_evidence) == 2:
            if opt_evidence["-O0"]["sha256"] == opt_evidence["-O2"]["sha256"]:
                errors.append("native -O0 and -O2 LLVM IR modules are identical")
        if len(native_outcomes) != 2:
            errors.append("native -O0 and -O2 runs did not complete")
        three_way = {
            "interpreter": baseline_interpreter_outcome.to_dict(),
            "native_o0": native_outcomes["-O0"].to_dict() if "-O0" in native_outcomes else None,
            "native_o2": native_outcomes["-O2"].to_dict() if "-O2" in native_outcomes else None,
        }
        record["three_way"] = three_way
        expected_outcome = outcome_from_expected(expected_data)
        if baseline_interpreter_outcome is not None and "-O0" in native_outcomes and "-O2" in native_outcomes:
            comparisons = (
                ("interpreter vs expected", baseline_interpreter_outcome.comparable(), expected_outcome.comparable()),
                ("native -O0 vs expected", native_outcomes["-O0"].comparable(), expected_outcome.comparable()),
                ("native -O2 vs expected", native_outcomes["-O2"].comparable(), expected_outcome.comparable()),
                ("interpreter vs native -O0", baseline_interpreter_outcome.comparable(), native_outcomes["-O0"].comparable()),
                ("interpreter vs native -O2", baseline_interpreter_outcome.comparable(), native_outcomes["-O2"].comparable()),
                ("native -O0 vs native -O2", native_outcomes["-O0"].comparable(), native_outcomes["-O2"].comparable()),
            )
            for label, left, right in comparisons:
                if left != right:
                    errors.append(f"three-way mismatch: {label}")
            for opt in ("-O0", "-O2"):
                outcome = native_outcomes[opt]
                if outcome.signal is not None:
                    errors.append(f"native {opt} signal {outcome.signal} is not a normal exit")
            if expected_data.get("mode") == "normal":
                for label, outcome in (
                    ("interpreter", baseline_interpreter_outcome),
                    ("native -O0", native_outcomes["-O0"]),
                    ("native -O2", native_outcomes["-O2"]),
                ):
                    if outcome.exit_code is None or not (
                        0 <= outcome.exit_code <= 125 and outcome.exit_code != 101
                    ):
                        errors.append(
                            f"{label} normal exit code {outcome.exit_code} is outside 0..125 "
                            "or equals 101"
                        )
            else:
                for label, outcome in (
                    ("interpreter", baseline_interpreter_outcome),
                    ("native -O0", native_outcomes["-O0"]),
                    ("native -O2", native_outcomes["-O2"]),
                ):
                    if outcome.exit_code != 101:
                        errors.append(f"{label} panic exit code is not 101")
                    if outcome.stdout != "":
                        errors.append(f"{label} panic stdout is not empty")
                    if PANIC_STDERR_PATTERN.fullmatch(outcome.stderr) is None:
                        errors.append(f"{label} panic stderr is not the exact single line")
        else:
            errors.append("three-way oracle inputs are incomplete")

        if baseline_events is not None:
            manifest_declares_globals = harness.get("module_globals", False) is True
            global_usage = coverage.derive_global_usage(module)
            coverage_result = coverage.check_coverage(
                baseline_events,
                expected_data.get("coverage", {}),
                requires_module_globals=manifest_declares_globals,
                global_usage=global_usage,
                manifest_declares_globals=manifest_declares_globals,
            )
            record["coverage"] = {
                "ok": coverage_result.ok,
                "failures": coverage_result.failures,
                "observed": coverage_result.observed,
                "contract": coverage_result.contract,
            }
            if not coverage_result.ok:
                errors.extend(f"coverage: {failure}" for failure in coverage_result.failures)
        else:
            errors.append("coverage events unavailable")

        if mutation_requested:
            mutation_records, mutation_failed = self._run_mutations(
                harness,
                module,
                source_bytes,
                source_path,
                bounds,
                expected_data,
                output_dir,
                logs_dir,
                mutation_specs,
                mutation_entries,
                tier_name,
            )
            record["mutations"] = mutation_records
            if mutation_failed:
                errors.append("one or more mutations were not killed")

        if errors:
            record["status"] = "failed"
            record["error"] = "; ".join(errors)
        else:
            record["status"] = "passed"
        record["duration_seconds"] = round(time.time() - harness_start, 3)
        if record["status"] == "passed":
            steps = record["coverage"]["observed"]["steps"] if record["coverage"] else 0
            print(
                f"formal-differential: {hid} {tier_name}: passed "
                f"(exit={baseline_interpreter_outcome.exit_code if baseline_interpreter_outcome else 'n/a'}, "
                f"steps={steps}, coverage=ok, duration={record['duration_seconds']}s)"
            )
        else:
            print(
                f"formal-differential: {hid} {tier_name}: {record['status']} "
                f"({record.get('error', '')})",
                file=sys.stderr,
            )
        return record

    def _run_mutations(
        self,
        harness: dict,
        module: Module,
        source_bytes: bytes,
        source_path: Path,
        bounds: machine.Bounds,
        expected_data: dict,
        output_dir: Path,
        logs_dir: Path,
        mutation_specs: dict[str, dict],
        mutation_entries: dict[str, dict],
        tier_name: str,
    ) -> tuple[list[dict], bool]:
        hid = harness["id"]
        expected_outcome = outcome_from_expected(expected_data)
        results: list[dict] = []
        any_failed = False
        for mid in harness.get("mutations", []):
            spec = mutation_specs[mid]
            mutation_start = time.time()
            result: dict[str, Any] = {
                "id": mid,
                "spec": None,
                "kind": spec.get("kind"),
                "fault_class": spec.get("fault_class"),
                "summary": spec.get("summary"),
                "status": "error",
                "reason": "",
                "duration_seconds": 0.0,
                "validation": {},
                "diff": None,
            }
            manifest_entry = mutation_entries.get(mid)
            if manifest_entry is not None:
                result["spec"] = manifest_entry.get("spec")
            if spec.get("kind") == "interpreter":
                result["validation"] = {
                    "independent_codec": "ok",
                    "official_decoder": "not-applicable",
                }
                hook = spec.get("hook")
                try:
                    alt = machine.Machine(module, source_bytes, bounds, meta_mutation=hook)
                    mutant_outcome, _ = alt.run()
                    if mutant_outcome.comparable() != expected_outcome.comparable():
                        result["status"] = "killed"
                        result["reason"] = "interpreter meta mutation outcome differs from golden baseline"
                        result["diff"] = {
                            "baseline": expected_outcome.to_dict(),
                            "mutant": mutant_outcome.to_dict(),
                        }
                    else:
                        result["status"] = "survived"
                        result["reason"] = "interpreter meta mutation outcome equals golden baseline"
                        result["diff"] = {
                            "baseline": expected_outcome.to_dict(),
                            "mutant": mutant_outcome.to_dict(),
                        }
                        any_failed = True
                except ModelError as error:
                    result["status"] = "error"
                    result["reason"] = str(error)
                    any_failed = True
                except Exception as error:  # pragma: no cover - defensive fail closed
                    result["status"] = "error"
                    result["reason"] = f"meta mutation error: {error}"
                    any_failed = True
                result["duration_seconds"] = round(time.time() - mutation_start, 3)
                results.append(result)
                print(
                    f"formal-differential: {hid} mutation {mid} {tier_name}: "
                    f"{result['status']} ({result['reason']})"
                )
                continue

            selector = spec.get("selector", {})
            replacement = spec.get("replacement", {})
            try:
                patched_dump, changed, description = apply_mir_mutation(
                    module, selector, replacement
                )
            except MutationError as error:
                result["status"] = "error"
                result["reason"] = str(error)
                result["validation"] = {
                    "independent_codec": "not-run",
                    "official_decoder": "not-run",
                }
                result["duration_seconds"] = round(time.time() - mutation_start, 3)
                any_failed = True
                results.append(result)
                print(
                    f"formal-differential: {hid} mutation {mid} {tier_name}: error ({result['reason']})",
                    file=sys.stderr,
                )
                continue
            if not changed:
                result["status"] = "survived"
                result["reason"] = "no-op mutation leaves MIR bytes unchanged"
                result["validation"] = {
                    "independent_codec": "ok",
                    "official_decoder": "not-applicable",
                    "description": description,
                }
                result["duration_seconds"] = round(time.time() - mutation_start, 3)
                any_failed = True
                results.append(result)
                print(
                    f"formal-differential: {hid} mutation {mid} {tier_name}: survived "
                    "(no-op mutation)"
                )
                continue
            try:
                patched_module = built_mir.decode_dump(patched_dump)
            except DecodeError as error:
                result["status"] = "error"
                result["reason"] = f"independent decoder rejected mutated MIR: {error}"
                result["validation"] = {
                    "independent_codec": "error",
                    "official_decoder": "not-run",
                    "description": description,
                }
                result["duration_seconds"] = round(time.time() - mutation_start, 3)
                any_failed = True
                results.append(result)
                print(
                    f"formal-differential: {hid} mutation {mid} {tier_name}: error "
                    f"({result['reason']})",
                    file=sys.stderr,
                )
                continue
            mutation_dir = output_dir / "work" / hid / "mutations" / mid
            mutation_dir.mkdir(parents=True, exist_ok=True)
            mutated_path = mutation_dir / "mutated.mir"
            mutated_path.write_text(patched_dump, encoding="ascii")
            official_proc = run_process(
                [
                    sys.executable,
                    str(self.official_decoder),
                    str(mutated_path),
                    str(source_path),
                ],
                mutation_dir,
                60,
                extra_env={"PYTHONDONTWRITEBYTECODE": "1"},
            )
            official_log = logs_dir / f"{hid}-mutation-{mid}-{tier_name}-official-decoder.log"
            if isinstance(official_proc, str):
                official_log.write_text(official_proc + "\n", encoding="ascii", errors="replace")
                result["status"] = "error"
                result["reason"] = f"official decoder invocation failed: {official_proc}"
                result["validation"] = {
                    "independent_codec": "ok",
                    "official_decoder": "error",
                    "description": description,
                }
                result["duration_seconds"] = round(time.time() - mutation_start, 3)
                any_failed = True
                results.append(result)
                print(
                    f"formal-differential: {hid} mutation {mid} {tier_name}: error "
                    f"({result['reason']})",
                    file=sys.stderr,
                )
                continue
            official_output = official_proc.stdout + official_proc.stderr
            official_log.write_text(
                official_output.decode("utf-8", errors="replace"),
                encoding="ascii",
                errors="replace",
            )
            if official_proc.returncode != 0 or b"built-mir functions=" not in official_proc.stdout:
                result["status"] = "error"
                result["reason"] = (
                    f"official decode-built-mir.py rejected mutated MIR "
                    f"(exit {official_proc.returncode})"
                )
                result["validation"] = {
                    "independent_codec": "ok",
                    "official_decoder": "error",
                    "official_exit_code": official_proc.returncode,
                    "description": description,
                }
                result["duration_seconds"] = round(time.time() - mutation_start, 3)
                any_failed = True
                results.append(result)
                print(
                    f"formal-differential: {hid} mutation {mid} {tier_name}: error "
                    f"({result['reason']})",
                    file=sys.stderr,
                )
                continue
            result["validation"] = {
                "independent_codec": "ok",
                "official_decoder": "ok",
                "official_exit_code": official_proc.returncode,
                "description": description,
                "mutated_sha256": sha256_bytes(patched_dump.encode("ascii")),
            }
            try:
                mutant_machine = machine.Machine(patched_module, source_bytes, bounds)
                mutant_outcome, _ = mutant_machine.run()
                if mutant_outcome.comparable() != expected_outcome.comparable():
                    result["status"] = "killed"
                    result["reason"] = "mutated MIR outcome differs from golden baseline"
                    result["diff"] = {
                        "baseline": expected_outcome.to_dict(),
                        "mutant": mutant_outcome.to_dict(),
                    }
                else:
                    result["status"] = "survived"
                    result["reason"] = "mutated MIR outcome equals golden baseline"
                    result["diff"] = {
                        "baseline": expected_outcome.to_dict(),
                        "mutant": mutant_outcome.to_dict(),
                    }
                    any_failed = True
            except UnsupportedModel as error:
                result["status"] = "error"
                result["reason"] = f"mutated MIR is unsupported: {error}"
                any_failed = True
            except BoundExhausted as error:
                result["status"] = "error"
                result["reason"] = f"mutated MIR exhausted bound: {error}"
                any_failed = True
            except TrapUB as error:
                result["status"] = "error"
                result["reason"] = f"mutated MIR trapped instead of producing an outcome: {error}"
                any_failed = True
            except DecodeError as error:
                result["status"] = "error"
                result["reason"] = f"mutated MIR semantic resolution failed: {error}"
                any_failed = True
            result["duration_seconds"] = round(time.time() - mutation_start, 3)
            results.append(result)
            if result["status"] == "killed":
                print(
                    f"formal-differential: {hid} mutation {mid} {tier_name}: killed "
                    f"(output_differs, official_decoder=ok, duration={result['duration_seconds']}s)"
                )
            else:
                print(
                    f"formal-differential: {hid} mutation {mid} {tier_name}: "
                    f"{result['status']} ({result['reason']})",
                    file=sys.stderr,
                )
        return results, any_failed

def platform_python_version() -> str:
    return sys.version.split()[0]


def repository_identity(repo_root: Path) -> dict:
    try:
        head = subprocess.run(
            ["git", "-c", "safe.directory=*", "-C", str(repo_root), "rev-parse", "HEAD"],
            capture_output=True,
            text=True,
            stdin=subprocess.DEVNULL,
        ).stdout.strip()
    except OSError:
        head = "unknown"
    try:
        status_output = subprocess.run(
            ["git", "-c", "safe.directory=*", "-C", str(repo_root), "status", "--porcelain"],
            capture_output=True,
            text=True,
            stdin=subprocess.DEVNULL,
        ).stdout
    except OSError:
        status_output = ""
    return {"head": head, "dirty": bool(status_output.strip())}


def run_process(
    command: list[str],
    cwd: Path,
    timeout: int,
    extra_env: Optional[dict[str, str]] = None,
) -> subprocess.CompletedProcess[bytes] | str:
    env = os.environ.copy()
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    if extra_env:
        env.update(extra_env)
    try:
        return subprocess.run(
            command,
            cwd=str(cwd),
            env=env,
            capture_output=True,
            timeout=timeout,
            stdin=subprocess.DEVNULL,
        )
    except subprocess.TimeoutExpired:
        return "process timeout"
    except OSError as error:
        return f"process invocation failed: {error}"


def run_native(executable: Path, timeout: int, max_output_bytes: int) -> Outcome:
    env = os.environ.copy()
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    try:
        proc = subprocess.Popen(
            [str(executable)],
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            env=env,
        )
    except OSError as error:
        return Outcome(False, None, None, "", f"run failed: {error}")
    if proc.stdout is None or proc.stderr is None:
        proc.kill()
        proc.wait()
        return Outcome(False, None, None, "", "run failed: missing output pipe")
    os.set_blocking(proc.stdout.fileno(), False)
    os.set_blocking(proc.stderr.fileno(), False)
    selector = selectors.DefaultSelector()
    selector.register(proc.stdout, selectors.EVENT_READ, "stdout")
    selector.register(proc.stderr, selectors.EVENT_READ, "stderr")
    buffers = {"stdout": bytearray(), "stderr": bytearray()}
    deadline = time.monotonic() + timeout
    timed_out = False
    try:
        while selector.get_map():
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                timed_out = True
                break
            events = selector.select(remaining)
            for key, _ in events:
                stream = key.fileobj
                try:
                    chunk = os.read(key.fd, 4096)
                except BlockingIOError:
                    continue
                except OSError:
                    chunk = b""
                if not chunk:
                    selector.unregister(stream)
                    stream.close()
                    continue
                buffers[key.data].extend(chunk)
                if len(buffers["stdout"]) + len(buffers["stderr"]) > max_output_bytes:
                    raise BoundExhausted("native-output-limit")
        if timed_out:
            return Outcome(False, None, None, "", "")
        remaining = max(0.0, deadline - time.monotonic())
        try:
            returncode = proc.wait(timeout=remaining)
        except subprocess.TimeoutExpired:
            return Outcome(False, None, None, "", "")
        stdout = bytes(buffers["stdout"]).decode("utf-8", errors="replace")
        stderr = bytes(buffers["stderr"]).decode("utf-8", errors="replace")
        if returncode < 0:
            return Outcome(False, None, -returncode, stdout, stderr)
        return Outcome(True, returncode, None, stdout, stderr)
    finally:
        for key in list(selector.get_map().values()):
            try:
                selector.unregister(key.fileobj)
            except Exception:
                pass
        selector.close()
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        for stream in (proc.stdout, proc.stderr):
            if stream is not None and not stream.closed:
                stream.close()


def verify_opt_level_ir(text: str, opt: str) -> tuple[bool, str]:
    if f'target triple = "{EXPECTED_TARGET}"' not in text:
        return False, f"target triple is not {EXPECTED_TARGET}"
    defines = []
    for line in text.splitlines():
        if line.startswith("define "):
            header = line.split("{", 1)[0].strip()
            defines.append(header)
    if not defines:
        return False, "LLVM IR has no function definitions"
    if opt == "-O0":
        for header in defines:
            if (
                "local_unnamed_addr" in header
                or "mustprogress" in header
                or "noundef" in header
                or re.search(r"\)\s+#[0-9]+", header) is not None
            ):
                return False, "O0 define carries optimizer attributes"
        return True, "no optimizer attributes on definitions"
    if opt == "-O2":
        if not any(
            "local_unnamed_addr" in header
            or "noundef" in header
            or re.search(r"\)\s+#[0-9]+", header) is not None
            for header in defines
        ):
            return False, "O2 defines lack optimizer attributes"
        return True, "optimizer attributes present on definitions"
    return False, f"unsupported optimization level {opt}"


def outcome_from_expected(expected: dict) -> Outcome:
    return Outcome(
        exited=True,
        exit_code=expected["exit_code"],
        signal=None,
        stdout=expected["stdout"],
        stderr=expected["stderr"],
    )


class MutationError(Exception):
    pass


def _find_function(module: Module, name: str):
    matches = [function for function in module.functions if function.name == name]
    if len(matches) != 1:
        raise MutationError(f"mutation selector function {name!r} is missing or ambiguous")
    return matches[0]


def _place_and_projection(place, index: int):
    if not place.projections:
        raise MutationError("mutation selector projection path is empty")
    if index < 0 or index >= len(place.projections):
        raise MutationError("mutation selector projection index is out of range")
    projection = place.projections[index]
    if projection.index_offset is None:
        raise MutationError("selected projection lacks an integer index offset")
    return projection


def apply_mir_mutation(
    module: Module,
    selector: dict,
    replacement: dict,
) -> tuple[str, bool, str]:
    if not isinstance(selector, dict):
        raise MutationError("MIR mutation selector must be an object")
    field = selector.get("field")
    field_valid = isinstance(field, str) and (
        field in MIR_MUTATION_FIELDS
        or re.fullmatch(
            r"rvalue\.global-addr\.projections\[[0-9]+\]\.index_local", field
        )
        is not None
    )
    if not field_valid:
        raise MutationError(f"unsupported mutation selector field: {field}")

    target_record = b""
    target_hex_line_index: Optional[int] = None
    offset: Optional[int] = None
    size = 0
    current_bytes = b""
    description = ""
    constant_patch = False

    if field == "global.constant.magnitude":
        global_index = selector.get("global")
        if (
            not isinstance(global_index, int)
            or isinstance(global_index, bool)
            or global_index < 0
            or global_index >= len(module.globals)
        ):
            raise MutationError("mutation selector global index is invalid")
        declaration = module.globals[global_index]
        constant = declaration.constant
        if constant.tag != "integer" or constant.magnitude_offset is None:
            raise MutationError("selected global constant is not an integer literal")
        target_record = declaration.record_bytes
        target_hex_line_index = declaration.hex_line_index
        offset = constant.magnitude_offset
        size = constant.magnitude_len or 0
        current_bytes = target_record[offset : offset + size]
        description = f"constant magnitude of global {global_index}"
        constant_patch = True
    elif field in RUNTIME_MUTATION_FIELDS:
        global_index = selector.get("global")
        if (
            not isinstance(global_index, int)
            or isinstance(global_index, bool)
            or global_index < 0
            or global_index >= len(module.globals)
        ):
            raise MutationError("mutation selector global index is invalid")
        operation_index = selector.get("operation")
        if (
            not isinstance(operation_index, int)
            or isinstance(operation_index, bool)
            or operation_index < 0
        ):
            raise MutationError("mutation selector operation index is invalid")
        declaration = module.globals[global_index]
        if operation_index >= len(declaration.runtime_operations):
            raise MutationError("mutation selector operation index is out of range")
        node = declaration.runtime_operations[operation_index]
        target_record = declaration.record_bytes
        target_hex_line_index = declaration.hex_line_index
        if field == "global.runtime.literal.magnitude":
            if node.kind != "literal" or node.constant is None:
                raise MutationError("runtime literal selector requires a literal operation")
            constant = node.constant
            if constant.tag != "integer" or constant.magnitude_offset is None:
                raise MutationError("runtime literal constant is not an integer literal")
            offset = constant.magnitude_offset
            size = constant.magnitude_len or 0
            current_bytes = target_record[offset : offset + size]
            description = (
                f"literal magnitude of global {global_index} runtime operation {operation_index}"
            )
            constant_patch = True
        elif field == "global.runtime.binary.op":
            if node.kind != "binary" or node.operation_offset is None:
                raise MutationError("runtime binary selector requires a binary operation")
            offset = node.operation_offset
            size = 1
            description = (
                f"binary operator tag of global {global_index} runtime operation {operation_index}"
            )
        else:
            if node.kind != "global-load" or node.definition_offset is None:
                raise MutationError(
                    "runtime global-load selector requires a global-load operation"
                )
            if set(replacement.keys()) != {"integer"}:
                raise MutationError(
                    "runtime global-load target mutation requires an integer global index"
                )
            target_index = replacement["integer"]
            if (
                not isinstance(target_index, int)
                or isinstance(target_index, bool)
                or target_index < 0
                or target_index >= len(module.globals)
            ):
                raise MutationError("runtime global-load replacement target index is invalid")
            offset = node.definition_offset
            size = 32
            description = (
                f"global-load target of global {global_index} runtime operation "
                f"{operation_index}"
            )
            new_bytes = module.globals[target_index].definition_key
            old_bytes = target_record[offset : offset + size]
            if len(old_bytes) != size:
                raise MutationError("mutation target lies outside the record")
            if new_bytes == old_bytes:
                return module.raw_dump, False, description
            patched_record = bytearray(target_record)
            patched_record[offset : offset + size] = new_bytes
            if target_hex_line_index is None:
                raise MutationError("mutation target record lacks a dump line index")
            lines = list(module.dump_lines)
            lines[target_hex_line_index] = bytes(patched_record).hex()
            return built_mir.render_dump_from_lines(lines), True, description
    else:
        function_name = selector.get("function")
        if not isinstance(function_name, str):
            raise MutationError("MIR mutation selector lacks a function name")
        function = _find_function(module, function_name)
        block_id = selector.get("block")
        if not isinstance(block_id, int) or isinstance(block_id, bool):
            raise MutationError("MIR mutation selector block is invalid")
        block = function.block_by_id(block_id)
        if block is None:
            raise MutationError(f"mutation selector block {block_id} is not present")
        target_record = function.record_bytes
        target_hex_line_index = function.hex_line_index
        projection_match = (
            re.fullmatch(
                r"rvalue\.global-addr\.projections\[([0-9]+)\]\.index_local", field
            )
            if isinstance(field, str)
            else None
        )
        if projection_match is not None:
            statement_index = selector.get("statement")
            if (
                not isinstance(statement_index, int)
                or isinstance(statement_index, bool)
                or statement_index < 0
                or statement_index >= len(block.statements)
            ):
                raise MutationError("mutation selector statement index is out of range")
            statement = block.statements[statement_index]
            if statement.kind != "assign" or statement.rvalue is None:
                raise MutationError("statement mutation selector requires an assignment")
            rvalue = statement.rvalue
            if rvalue.kind != "global-addr":
                raise MutationError(
                    "global-addr projection selector requires a global-addr rvalue"
                )
            projection_index = int(projection_match.group(1))
            if projection_index >= len(rvalue.projections):
                raise MutationError("mutation projection index is out of range")
            projection = rvalue.projections[projection_index]
            if projection.kind != "index" or projection.index_offset is None:
                raise MutationError("selected projection is not an indexed projection")
            offset = projection.index_offset
            size = 4
            description = f"index local of global-addr projection {projection_index}"
        elif selector.get("terminator") is True:
            terminator = block.terminator
            if field.startswith("terminator.switch.arms["):
                match = re.fullmatch(r"terminator\.switch\.arms\[([0-9]+)\]\.target", field)
                if terminator.kind != "switch" or match is None:
                    raise MutationError(
                        "switch arm target selector does not match a switch terminator"
                    )
                arm_index = int(match.group(1))
                if arm_index >= len(terminator.arms):
                    raise MutationError("switch arm index is out of range")
                offset = terminator.arms[arm_index].target_offset
                size = 4
                description = f"switch arm {arm_index} target"
            elif field == "terminator.switch.default_target":
                if terminator.kind != "switch" or terminator.default_target_offset is None:
                    raise MutationError("default target selector requires a switch terminator")
                offset = terminator.default_target_offset
                size = 4
                description = "switch default target"
            elif field == "terminator.goto.target":
                if terminator.kind != "goto" or terminator.target_offset is None:
                    raise MutationError("goto target selector requires a goto terminator")
                offset = terminator.target_offset
                size = 4
                description = "goto target"
            else:
                raise MutationError(f"unsupported terminator mutation field: {field}")
        else:
            statement_index = selector.get("statement")
            if (
                not isinstance(statement_index, int)
                or isinstance(statement_index, bool)
                or statement_index < 0
                or statement_index >= len(block.statements)
            ):
                raise MutationError("mutation selector statement index is out of range")
            statement = block.statements[statement_index]
            if statement.kind != "assign" or statement.rvalue is None:
                raise MutationError("statement mutation selector requires an assignment")
            rvalue = statement.rvalue
            if field == "arithmetic.op":
                if rvalue.kind != "arithmetic" or rvalue.op_offset is None:
                    raise MutationError("arithmetic.op selector requires an arithmetic rvalue")
                offset = rvalue.op_offset
                size = 1
                description = "arithmetic operator tag"
            elif field == "comparison.op":
                if rvalue.kind != "comparison" or rvalue.op_offset is None:
                    raise MutationError("comparison.op selector requires a comparison rvalue")
                offset = rvalue.op_offset
                size = 1
                description = "comparison operator tag"
            elif field in (
                "arithmetic.left.constant.magnitude",
                "arithmetic.right.constant.magnitude",
            ):
                if rvalue.kind != "arithmetic":
                    raise MutationError(
                        "constant magnitude selector requires an arithmetic rvalue"
                    )
                operand = rvalue.left if ".left." in field else rvalue.right
                if operand is None or operand.kind != "const" or operand.constant is None:
                    raise MutationError("selected arithmetic operand is not a constant")
                constant = operand.constant
                if constant.tag != "integer" or constant.magnitude_offset is None:
                    raise MutationError("selected constant is not an integer literal")
                offset = constant.magnitude_offset
                size = constant.magnitude_len or 0
                current_bytes = target_record[offset : offset + size]
                description = f"constant magnitude of {field}"
                constant_patch = True
            elif field == "use.operand.constant.magnitude":
                if (
                    rvalue.kind != "use"
                    or rvalue.operand is None
                    or rvalue.operand.kind != "const"
                ):
                    raise MutationError("use constant selector requires a use rvalue constant")
                constant = rvalue.operand.constant
                if (
                    constant is None
                    or constant.tag != "integer"
                    or constant.magnitude_offset is None
                ):
                    raise MutationError("selected constant is not an integer literal")
                offset = constant.magnitude_offset
                size = constant.magnitude_len or 0
                current_bytes = target_record[offset : offset + size]
                description = "use operand constant magnitude"
                constant_patch = True
            elif field.startswith("destination.projections[") or field.startswith(
                "use.operand.place.projections["
            ):
                match = re.fullmatch(
                    r"(destination|use\.operand\.place)\.projections\[([0-9]+)\]"
                    r"\.positional_index",
                    field,
                )
                if match is None:
                    raise MutationError("unsupported projection selector")
                projection_index = int(match.group(2))
                if match.group(1) == "destination":
                    place = statement.destination
                else:
                    if rvalue.kind != "use" or rvalue.operand is None:
                        raise MutationError("use.operand.place selector requires a use rvalue")
                    place = rvalue.operand.place
                if place is None:
                    raise MutationError("selected statement lacks a place")
                projection = _place_and_projection(place, projection_index)
                offset = projection.index_offset
                size = 4
                description = f"projection {projection_index} positional index"
            else:
                raise MutationError(f"unsupported statement mutation field: {field}")

    if offset is None or size <= 0:
        raise MutationError("mutation target offset is invalid")
    old_bytes = target_record[offset : offset + size]
    if len(old_bytes) != size:
        raise MutationError("mutation target lies outside the record")
    if constant_patch:
        if set(replacement.keys()) != {"integer"}:
            raise MutationError("constant magnitude mutation requires an integer replacement")
        new_value = replacement["integer"]
        if not isinstance(new_value, int) or new_value < 0:
            raise MutationError("integer replacement must be non-negative")
        if size == 0:
            if new_value != 0:
                raise MutationError("non-zero value does not fit empty magnitude")
            new_bytes = b""
        else:
            width_bytes = (new_value.bit_length() + 7) // 8
            if width_bytes != size:
                raise MutationError(
                    f"replacement integer {new_value} does not fit {size} magnitude bytes"
                )
            new_bytes = new_value.to_bytes(size, "big")
            if new_bytes[0] == 0:
                raise MutationError("replacement magnitude would have a leading zero")
        if new_bytes == old_bytes:
            return module.raw_dump, False, description
        patched_record = bytearray(target_record)
        patched_record[offset : offset + size] = new_bytes
    else:
        if size == 1:
            if set(replacement.keys()) != {"byte"}:
                raise MutationError("byte mutation requires a byte replacement")
            value = replacement["byte"]
            if not isinstance(value, int) or isinstance(value, bool) or not 0 <= value <= 255:
                raise MutationError("byte replacement is invalid")
            new_bytes = bytes([value])
        elif size == 4:
            if set(replacement.keys()) != {"uint32"}:
                raise MutationError("uint32 mutation requires a uint32 replacement")
            value = replacement["uint32"]
            if (
                not isinstance(value, int)
                or isinstance(value, bool)
                or not 1 <= value <= 0xFFFFFFFF
            ):
                raise MutationError("uint32 replacement is invalid")
            new_bytes = value.to_bytes(4, "big")
        else:
            raise MutationError("unsupported mutation patch width")
        if new_bytes == old_bytes:
            return module.raw_dump, False, description
        patched_record = bytearray(target_record)
        patched_record[offset : offset + size] = new_bytes
    if target_hex_line_index is None:
        raise MutationError("mutation target record lacks a dump line index")
    lines = list(module.dump_lines)
    lines[target_hex_line_index] = bytes(patched_record).hex()
    return built_mir.render_dump_from_lines(lines), True, description

def main(argv: list[str]) -> int:
    if len(argv) < 3:
        usage()
        return 2
    script_dir = Path(argv[1]).resolve()
    repo_root = Path(argv[2]).resolve()
    args = argv[3:]
    runner = Runner(script_dir, repo_root)
    if not args:
        usage()
        return 2
    command = args[0]
    rest = args[1:]
    if command == "list":
        return runner.list_harnesses()
    if command == "verify-manifest":
        return runner.verify_manifest()
    if command == "self-test":
        return runner.self_test()
    if command == "run":
        return runner.run_command(rest)
    print(f"formal-differential: unknown subcommand: {command}", file=sys.stderr)
    usage()
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
