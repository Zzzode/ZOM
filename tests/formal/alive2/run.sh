#!/usr/bin/env bash
# Alive2 LLVM IR translation validation runner for RFC 0071 Track A Layer 3 Stages 2a and 2b.
#
# Subcommands:
#   list
#   verify-manifest
#   self-test
#   run --tier tier0|tier1 [--harness ID] [--mutation]
#
# Exit codes: 0 success, 1 verification, mutation, or anti-vacuity failure,
# 2 usage, manifest, missing or mismatched tool, or invalid output directory.
# Every failure is closed: no harness, function, or mutation may be skipped.

set -u
set -o pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../../.." && pwd)"

if ! command -v python3 >/dev/null 2>&1; then
  echo "formal-alive2: python3 is required" >&2
  exit 2
fi

exec python3 - "$SCRIPT_DIR" "$REPO_ROOT" "$@" <<'PY'
import ctypes
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

SCRIPT_DIR = Path(sys.argv[1]).resolve()
REPO_ROOT = Path(sys.argv[2]).resolve()
ARGS = sys.argv[3:]

MANIFEST = REPO_ROOT / "tests" / "formal" / "assurance-manifest.json"
CORPUS_DIR = SCRIPT_DIR / "corpus"
MUTATION_DIR = SCRIPT_DIR / "mutations"

EXPECTED_TOOL_RELEASE = "v22.0"
EXPECTED_TOOL_RELEASE_LINE = "version v22.0"
EXPECTED_ALIVE2_COMMIT = "0dc2be5f04ccb61caebb909a610968cb2348f196"
EXPECTED_ALIVE2_CHECKOUT_PREFIX = EXPECTED_ALIVE2_COMMIT[:12]
EXPECTED_ALIVE2_REPO_PARTS = ["AliveToolkit", "alive2"]
EXPECTED_LLVM_VERSION = "22.1.8"
EXPECTED_Z3_SERIES = [4, 8]
EXPECTED_TARGET = "x86_64-unknown-linux-gnu"
EXPECTED_OPT_LEVELS = ["-O0", "-O2"]
MIN_MUTATIONS = 6
MIN_FAULT_CLASSES = 6
ALIVE2_ENTRY_FUNCTION_PATTERN = re.compile(
    r"(?:zom\.function\.[0-9]+|zom\.module_init|zom\.module_init\.body|zom\.entry|"
    r"zom\.module\.init\.[0-9a-f]{64})"
)

FORBIDDEN_KEYS = {
    "version", "schema_version", "schemaVersion", "release_version", "releaseVersion",
    "format_version", "protocol_version", "timestamp", "created_at", "updated_at",
    "path", "paths", "commit", "commit_sha", "head", "revision",
}

SUMMARY_PATTERNS = {
    "correct": r"(?m)^\s*(\d+)\s+correct transformations\s*$",
    "incorrect": r"(?m)^\s*(\d+)\s+incorrect transformations\s*$",
    "failed_to_prove": r"(?m)^\s*(\d+)\s+failed-to-prove transformations\s*$",
    "alive2_errors": r"(?m)^\s*(\d+)\s+Alive2 errors\s*$",
}


def usage():
    print(
        "usage: run.sh list | verify-manifest | self-test | run --tier tier0|tier1 [--harness ID] [--mutation]",
        file=sys.stderr,
    )


def sha256_bytes(data):
    return hashlib.sha256(data).hexdigest()


def load_manifest_raw():
    raw = MANIFEST.read_bytes()
    return raw, raw.decode("ascii")


def load_manifest():
    _, text = load_manifest_raw()
    return json.loads(text)


def check_path_separators(value, top_key=None, fail=None):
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


def verify_manifest():
    if not MANIFEST.is_file():
        print(f"formal-alive2: manifest missing: {MANIFEST}", file=sys.stderr)
        return 2
    try:
        raw, text = load_manifest_raw()
    except UnicodeDecodeError:
        print("manifest contract FAIL: non-ASCII content", file=sys.stderr)
        return 1
    try:
        data = json.loads(text)
    except json.JSONDecodeError as error:
        print(f"manifest contract FAIL: invalid JSON: {error}", file=sys.stderr)
        return 1

    errors = []

    def fail(message):
        errors.append(message)

    def validate_declared_globals(owner_label, declared_globals, required_stage2b):
        if declared_globals is None:
            if required_stage2b:
                fail(f"{owner_label}: Stage 2b harness must declare source global metadata")
            return
        if not isinstance(declared_globals, dict):
            fail(f"{owner_label}: globals must be an object keyed by opt level")
            return
        declared_keys = set(declared_globals.keys())
        if declared_keys not in (set(EXPECTED_OPT_LEVELS), {"-O0"}):
            fail(f"{owner_label}: globals must declare -O0 and optionally -O2")
            return
        stage_symbols = {}
        for opt in sorted(declared_keys):
            entries = declared_globals.get(opt)
            if not isinstance(entries, list) or not entries:
                fail(f"{owner_label}: globals {opt} must be a non-empty list")
                continue
            seen_symbols = set()
            for entry in entries:
                if not isinstance(entry, dict):
                    fail(f"{owner_label}: globals {opt} entry must be an object")
                    continue
                if set(entry.keys()) != {
                    "symbol", "alignment", "linkage", "visibility", "storage_class"
                }:
                    fail(f"{owner_label}: globals {opt} entry has unexpected fields")
                    continue
                symbol = entry.get("symbol")
                if not isinstance(symbol, str) or re.fullmatch(
                    r"zom\.global\.[0-9a-f]{64}", symbol
                ) is None:
                    fail(f"{owner_label}: globals {opt} symbol is malformed: {symbol}")
                    continue
                if symbol in seen_symbols:
                    fail(f"{owner_label}: globals {opt} repeats symbol {symbol}")
                    continue
                seen_symbols.add(symbol)
                alignment = entry.get("alignment")
                if (
                    not isinstance(alignment, int)
                    or isinstance(alignment, bool)
                    or alignment <= 0
                    or (alignment & (alignment - 1)) != 0
                ):
                    fail(f"{owner_label}: globals {opt} alignment must be a positive power of two")
                if entry.get("linkage") not in ("internal", "external"):
                    fail(f"{owner_label}: globals {opt} linkage must be internal or external")
                if entry.get("visibility") != "default":
                    fail(f"{owner_label}: globals {opt} visibility must be default")
                if entry.get("storage_class") not in ("constant", "global"):
                    fail(f"{owner_label}: globals {opt} storage_class must be constant or global")
            if not seen_symbols:
                fail(f"{owner_label}: globals {opt} must declare at least one global")
            stage_symbols[opt] = seen_symbols
        if "-O0" in stage_symbols and "-O2" in stage_symbols:
            if not stage_symbols["-O2"].issubset(stage_symbols["-O0"]):
                fail(f"{owner_label}: globals -O2 symbols must be declared by -O0")

    canonical = json.dumps(data, indent=2, sort_keys=True, ensure_ascii=True) + "\n"
    if canonical != text:
        fail("manifest is not canonical deterministic JSON (sorted keys, two-space indent, ASCII)")
    if data.get("contract") != "zom-assurance-manifest":
        fail("unexpected contract identifier")

    check_path_separators(data, None, fail)
    if re.search(r"\d{4}-\d{2}-\d{2}", text):
        fail("manifest contains an ISO timestamp")
    if re.search(r"(?i)(?<![A-Za-z0-9_.-])v[0-9]+\b(?!\.[0-9])", text):
        fail("manifest contains an internal version token")
    if re.search(r"\b[A-Za-z0-9_]*V[0-9]+\b", text):
        fail("manifest contains an API generation token")
    if re.search(r"\b[0-9a-f]{40}\b", text):
        fail("manifest contains a 40-hex commit SHA")

    def walk(value, key=None):
        if isinstance(value, dict):
            for child_key, child in value.items():
                if child_key.lower() in {k.lower() for k in FORBIDDEN_KEYS}:
                    fail(f"manifest contains forbidden key {child_key}")
                walk(child, child_key)
        elif isinstance(value, list):
            for child in value:
                walk(child, key)
        elif isinstance(value, str):
            if key != "sha256" and re.fullmatch(r"[0-9a-f]{64}", value):
                fail(f"unexpected 64-hex value under key {key}")

    walk(data)

    tools = data.get("tools", {})
    alive2 = tools.get("alive2", {}) if isinstance(tools, dict) else {}
    if not isinstance(alive2, dict):
        fail("tools.alive2 is missing")
        alive2 = {}
    if alive2.get("name") != "alive2":
        fail("tools.alive2 name is not alive2")
    if alive2.get("release") != EXPECTED_TOOL_RELEASE:
        fail("tools.alive2 release is not pinned to v22.0")
    if alive2.get("binary") != "alive-tv":
        fail("tools.alive2 binary must be alive-tv")
    if alive2.get("source_repository") != EXPECTED_ALIVE2_REPO_PARTS:
        fail("tools.alive2 source_repository must declare AliveToolkit and alive2")
    if alive2.get("source_tag") != EXPECTED_TOOL_RELEASE:
        fail("tools.alive2 source_tag must be v22.0")
    if alive2.get("source_checkout_prefix") != EXPECTED_ALIVE2_CHECKOUT_PREFIX:
        fail("tools.alive2 source_checkout_prefix does not match the pinned Alive2 checkout")
    if alive2.get("llvm_requirement") != "22.1.8-rtti":
        fail("tools.alive2 llvm_requirement must be 22.1.8-rtti")
    if alive2.get("smt_solver") != "z3":
        fail("tools.alive2 smt_solver must be z3")
    if alive2.get("smt_series") != "4.8":
        fail("tools.alive2 smt_series must be 4.8")
    build_options = alive2.get("build_options")
    if not (isinstance(build_options, list) and "-DBUILD_TV=1" in build_options):
        fail("tools.alive2 build_options must include -DBUILD_TV=1")
    if alive2.get("rfc0067_level4_binding") != "OPEN":
        fail("tools.alive2 rfc0067_level4_binding must be OPEN")
    top_tcb = data.get("tcb", [])
    if not isinstance(top_tcb, list) or not any(
        isinstance(item, dict) and str(item.get("class", "")).startswith("alive2-")
        for item in top_tcb
    ):
        fail("tcb ledger missing Alive2 TCB declarations")

    deferred = data.get("deferred_components", [])
    if not isinstance(deferred, list):
        fail("deferred_components must be a list")
        deferred = []
    deferred_json = json.dumps(deferred)
    if "Stage 3" not in deferred_json:
        fail("deferred_components missing Stage 3 token")
    alive2_deferred = [
        item for item in deferred
        if isinstance(item, dict) and "Alive2" in str(item.get("component", ""))
    ]
    if not alive2_deferred:
        fail("deferred_components missing the Alive2 deferral entry")
    else:
        combined = " ".join(
            str(item.get("component", "")) + " " + str(item.get("reason", ""))
            for item in alive2_deferred
        )
        for token in ("Stage 2a", "x86-64", "AArch64", "OPEN", "deferred"):
            if token not in combined:
                fail(f"Alive2 deferred entry must state {token}")
        if "deferred and not implemented by the Stage 1a-0" in combined:
            fail("Alive2 deferred entry still describes the pre-Stage 2a deferral")

    harnesses = data.get("alive2_harnesses", [])
    if not isinstance(harnesses, list) or not harnesses:
        fail("alive2_harnesses is missing or empty")
        harnesses = []

    corpus_files = sorted(path.name for path in CORPUS_DIR.glob("*.zom"))
    mutation_files = sorted(path.name for path in MUTATION_DIR.glob("*.patch"))
    manifest_ids = [item.get("id") for item in harnesses if isinstance(item, dict)]
    if len(set(manifest_ids)) != len(manifest_ids):
        fail("alive2_harnesses contains duplicate ids")
    referenced_sources = []
    referenced_patches = set()
    fault_classes = set()
    total_mutations = 0
    tier0_harness_count = 0

    for harness in harnesses:
        if not isinstance(harness, dict):
            fail("alive2_harnesses entry must be an object")
            continue
        hid = harness.get("id", "<missing>")
        for field in ("id", "component", "layer", "stage", "harness", "target"):
            if not isinstance(harness.get(field), str) or not harness.get(field):
                fail(f"{hid}: missing {field}")
        if not re.fullmatch(r"alive2-[a-z0-9-]+", str(hid)):
            fail(f"{hid}: invalid harness id")
        if harness.get("layer") != "Layer 3a":
            fail(f"{hid}: layer must be Layer 3a")
        if harness.get("stage") not in ("Stage 2a", "Stage 2b"):
            fail(f"{hid}: stage must be Stage 2a or Stage 2b")
        if harness.get("target") != EXPECTED_TARGET:
            fail(f"{hid}: target must be {EXPECTED_TARGET}")
        validate_declared_globals(
            hid, harness.get("globals"), harness.get("stage") == "Stage 2b"
        )
        harness_file = harness.get("harness")
        if not isinstance(harness_file, str) or harness_file not in corpus_files:
            fail(f"{hid}: harness source file missing: {harness_file}")
        else:
            referenced_sources.append(harness_file)
            try:
                (CORPUS_DIR / harness_file).read_bytes().decode("ascii")
            except UnicodeDecodeError:
                fail(f"{hid}: corpus source is not ASCII: {harness_file}")

        extra_functions_count = 0
        if "extra_modules" in harness:
            module_name = harness.get("module")
            if not isinstance(module_name, str) or re.fullmatch(
                r"[A-Za-z0-9_-]+(\.[A-Za-z0-9_-]+)*", module_name
            ) is None:
                fail(f"{hid}: multi-module harness requires a safe module name")
                module_name = ""
            extra_modules = harness.get("extra_modules")
            if not isinstance(extra_modules, list) or not extra_modules:
                fail(f"{hid}: extra_modules must be a non-empty list")
                extra_modules = []
            tcb_text = " ".join(
                str(item) for item in harness.get("tcb", []) if isinstance(item, str)
            ).lower()
            if "cross-object linking" not in tcb_text or "outside" not in tcb_text:
                fail(
                    f"{hid}: multi-module harness TCB must declare cross-object linking "
                    "outside the model"
                )
            seen_modules = {module_name}
            seen_files = {"main.zom"}
            for extra in extra_modules:
                if not isinstance(extra, dict):
                    fail(f"{hid}: extra_modules entry must be an object")
                    continue
                if set(extra.keys()) != {"module", "file", "source", "entries", "globals"}:
                    fail(f"{hid}: extra_modules entry has unexpected fields")
                    continue
                extra_module = extra.get("module")
                if not isinstance(extra_module, str) or re.fullmatch(
                    r"[A-Za-z0-9_-]+(\.[A-Za-z0-9_-]+)*", extra_module
                ) is None:
                    fail(f"{hid}: extra module name is invalid: {extra_module}")
                    continue
                if extra_module in seen_modules:
                    fail(f"{hid}: duplicate module name: {extra_module}")
                    continue
                seen_modules.add(extra_module)
                extra_file = extra.get("file")
                if not isinstance(extra_file, str) or re.fullmatch(
                    r"[A-Za-z0-9_.-]+[.]zom", extra_file
                ) is None or extra_file in seen_files:
                    fail(f"{hid}: extra module file name is invalid: {extra_file}")
                    continue
                seen_files.add(extra_file)
                extra_source = extra.get("source")
                if not isinstance(extra_source, str) or extra_source not in corpus_files:
                    fail(f"{hid}: extra module source file missing: {extra_source}")
                else:
                    referenced_sources.append(extra_source)
                    try:
                        (CORPUS_DIR / extra_source).read_bytes().decode("ascii")
                    except UnicodeDecodeError:
                        fail(f"{hid}: corpus source is not ASCII: {extra_source}")
                extra_entries = extra.get("entries")
                if not isinstance(extra_entries, list):
                    fail(f"{hid}: extra module {extra_module} entries must be a list")
                    extra_entries = []
                extra_functions = []
                for entry in extra_entries:
                    if not isinstance(entry, dict):
                        fail(f"{hid}: extra module {extra_module} entry must be an object")
                        continue
                    function = entry.get("function")
                    if not isinstance(function, str) or not ALIVE2_ENTRY_FUNCTION_PATTERN.fullmatch(
                        function
                    ):
                        fail(f"{hid}: extra module {extra_module} invalid function: {function}")
                        continue
                    if function in extra_functions:
                        fail(f"{hid}: extra module {extra_module} duplicate function: {function}")
                        continue
                    if not isinstance(entry.get("source"), str) or not entry.get("source"):
                        fail(f"{hid}: extra module {extra_module} entry missing source")
                    extra_functions.append(function)
                extra_functions_count += len(extra_functions)
                validate_declared_globals(
                    f"{hid}/{extra_module}", extra.get("globals"), True
                )
        entries = harness.get("entries")
        functions = []
        if not isinstance(entries, list) or not entries:
            fail(f"{hid}: entries missing or empty")
            entries = []
        for entry in entries:
            if not isinstance(entry, dict):
                fail(f"{hid}: entry must be an object")
                continue
            function = entry.get("function")
            if not isinstance(function, str) or not ALIVE2_ENTRY_FUNCTION_PATTERN.fullmatch(
                function
            ):
                fail(f"{hid}: invalid entry function: {function}")
                continue
            if function in functions:
                fail(f"{hid}: duplicate entry function: {function}")
            if not isinstance(entry.get("source"), str) or not entry.get("source"):
                fail(f"{hid}: entry {function} missing source")
            functions.append(function)
        if not functions:
            fail(f"{hid}: manifest entries must declare at least one function")
        total_functions = len(functions) + extra_functions_count

        for list_field in ("properties", "tcb"):
            value = harness.get(list_field)
            if not isinstance(value, list) or not value:
                fail(f"{hid}: missing {list_field}")
            elif any(not isinstance(item, str) or not item.strip() for item in value):
                fail(f"{hid}: {list_field} entries must be non-empty strings")

        allow = harness.get("tcb_allowlist")
        if not isinstance(allow, dict):
            fail(f"{hid}: missing tcb_allowlist")
        else:
            if set(allow.keys()) != {"intrinsic_prefixes", "runtime_symbols"}:
                fail(f"{hid}: tcb_allowlist must declare intrinsic_prefixes and runtime_symbols")
            prefixes = allow.get("intrinsic_prefixes")
            runtime_symbols = allow.get("runtime_symbols")
            if not isinstance(prefixes, list) or not prefixes:
                fail(f"{hid}: tcb_allowlist intrinsic_prefixes must be a non-empty list")
            else:
                for prefix in prefixes:
                    if not isinstance(prefix, str) or not prefix.startswith("llvm."):
                        fail(f"{hid}: intrinsic prefix must start with llvm.: {prefix}")
            if not isinstance(runtime_symbols, list):
                fail(f"{hid}: tcb_allowlist runtime_symbols must be a list")
            else:
                for symbol in runtime_symbols:
                    if not isinstance(symbol, str) or not re.fullmatch(
                        r"__zom_[A-Za-z0-9_]+", symbol
                    ):
                        fail(f"{hid}: runtime symbol must explicitly name a __zom_ symbol: {symbol}")

        tiers = harness.get("tiers")
        if not isinstance(tiers, dict) or not tiers:
            fail(f"{hid}: tiers missing or empty")
            tiers = {}
        elif not set(tiers.keys()).issubset({"tier0", "tier1"}) or "tier1" not in tiers:
            fail(f"{hid}: tiers must declare tier1 and optional tier0")
        if "tier0" in tiers:
            tier0_harness_count += 1
        tier_bounds = {}
        for tier_name in ("tier0", "tier1"):
            if tier_name not in tiers:
                continue
            tier = tiers[tier_name]
            if not isinstance(tier, dict):
                fail(f"{hid}: {tier_name} must be an object")
                continue
            bounds = tier.get("bounds")
            if not isinstance(bounds, dict) or not bounds:
                fail(f"{hid}: {tier_name} missing bounds")
                continue
            required_bounds = {
                "alive2_process_timeout_seconds",
                "expected_functions",
                "opt_levels",
                "smt_timeout_ms",
                "target_triple",
            }
            if not required_bounds.issubset(bounds.keys()):
                fail(f"{hid}: {tier_name} bounds missing required entries")
                continue
            for field in ("alive2_process_timeout_seconds", "expected_functions", "smt_timeout_ms"):
                value = bounds.get(field)
                if not isinstance(value, int) or isinstance(value, bool) or value <= 0:
                    fail(f"{hid}: {tier_name} bounds {field} must be a positive integer")
            expected_functions = bounds.get("expected_functions")
            if isinstance(expected_functions, int) and not isinstance(expected_functions, bool):
                if expected_functions != total_functions:
                    fail(f"{hid}: {tier_name} expected_functions must equal entries length")
            opt_levels = bounds.get("opt_levels")
            if opt_levels != EXPECTED_OPT_LEVELS:
                writable_declared = any(
                    isinstance(entry, dict) and entry.get("storage_class") == "global"
                    for entry in harness.get("globals", {}).get("-O0", [])
                )
                if opt_levels != ["-O0"] or not writable_declared:
                    fail(
                        f"{hid}: {tier_name} bounds opt_levels must be -O0 and -O2 "
                        "(single -O0 requires declared writable module globals)"
                    )
            if bounds.get("target_triple") != EXPECTED_TARGET:
                fail(f"{hid}: {tier_name} bounds target_triple must be {EXPECTED_TARGET}")
            tier_bounds[tier_name] = bounds
        if "tier0" in tier_bounds and "tier1" in tier_bounds:
            if tier_bounds["tier0"]["smt_timeout_ms"] >= tier_bounds["tier1"]["smt_timeout_ms"]:
                fail(f"{hid}: tier1 must use a deeper SMT timeout budget than tier0")
            if (
                tier_bounds["tier0"]["alive2_process_timeout_seconds"]
                > tier_bounds["tier1"]["alive2_process_timeout_seconds"]
            ):
                fail(f"{hid}: tier1 process timeout must not be smaller than tier0")

        mutations = harness.get("mutations")
        if not isinstance(mutations, list) or not mutations:
            fail(f"{hid}: mutations missing or empty")
            mutations = []
        for mutation in mutations:
            if not isinstance(mutation, dict):
                fail(f"{hid}: mutation must be an object")
                continue
            patch = mutation.get("patch")
            if not isinstance(patch, str) or patch not in mutation_files:
                fail(f"{hid}: mutation patch missing: {patch}")
                continue
            if patch in referenced_patches:
                fail(f"{hid}: duplicate mutation patch reference: {patch}")
            referenced_patches.add(patch)
            if mutation.get("side") != "target":
                fail(f"{hid}: mutation {patch} side must be target")
            declared_opt_levels = {
                opt
                for tier_bounds_value in tier_bounds.values()
                for opt in tier_bounds_value.get("opt_levels", [])
            }
            mutation_opt = mutation.get("opt_level")
            if mutation_opt not in ("-O0", "-O2") or mutation_opt not in declared_opt_levels:
                fail(f"{hid}: mutation {patch} opt_level must be a declared opt level")
            if not isinstance(mutation.get("summary"), str) or not mutation.get("summary"):
                fail(f"{hid}: mutation {patch} missing summary")
            fault_class = mutation.get("fault_class")
            if not isinstance(fault_class, str) or not fault_class:
                fail(f"{hid}: mutation {patch} missing fault_class")
            else:
                fault_classes.add(fault_class)
            expect = mutation.get("expect_incorrect_min")
            if not isinstance(expect, int) or isinstance(expect, bool) or expect != 1:
                fail(f"{hid}: mutation {patch} expect_incorrect_min must be 1")
            patch_path = MUTATION_DIR / patch
            try:
                patch_text = patch_path.read_bytes().decode("ascii")
            except UnicodeDecodeError:
                fail(f"{hid}: mutation patch is not ASCII: {patch}")
                continue
            if not patch_text.startswith("--- a/target.ll\n"):
                fail(f"{hid}: mutation patch must target a/target.ll: {patch}")
            if "\n+++ b/target.ll\n" not in patch_text or "\n@@" not in patch_text:
                fail(f"{hid}: mutation patch is not a unified diff against target.ll: {patch}")
            total_mutations += 1

    if sorted(referenced_sources) != corpus_files:
        fail("alive2_harnesses harness files do not match corpus source files")
    if sorted(referenced_patches) != mutation_files:
        fail("manifest mutation patches do not match mutation patch files")
    if total_mutations < MIN_MUTATIONS:
        fail(f"alive2 mutations must declare at least {MIN_MUTATIONS} patches")
    if len(fault_classes) < MIN_FAULT_CLASSES:
        fail(f"alive2 mutations must cover at least {MIN_FAULT_CLASSES} distinct fault classes")
    if tier0_harness_count == 0:
        fail("tier0 must select at least one fast harness")
    elif tier0_harness_count >= len(harnesses):
        fail("tier0 must be a strict fast subset of the tier1 corpus")

    if errors:
        for error in errors:
            print(f"manifest contract FAIL: {error}", file=sys.stderr)
        return 1
    print("manifest contract OK")
    return 0


def list_harnesses():
    try:
        data = load_manifest()
    except Exception as error:
        print(f"formal-alive2: cannot read manifest: {error}", file=sys.stderr)
        return 2
    for harness in data.get("alive2_harnesses", []):
        tiers = ",".join(sorted(harness.get("tiers", {}).keys()))
        functions = ",".join(entry.get("function", "") for entry in harness.get("entries", []))
        patches = ",".join(item.get("patch", "") for item in harness.get("mutations", []))
        print(
            f"{harness['id']}\ttiers={tiers}\t"
            f"functions={functions}\tmutations={patches}"
        )
    return 0


def detect_z3(alive_tv_bin):
    candidates = []
    ldd_tool = shutil.which("ldd")
    if ldd_tool is not None:
        try:
            proc = subprocess.run(
                [ldd_tool, str(alive_tv_bin)],
                capture_output=True,
                text=True,
                timeout=30,
                stdin=subprocess.DEVNULL,
            )
        except (OSError, subprocess.TimeoutExpired):
            proc = None
        if proc is not None and proc.returncode == 0:
            for line in proc.stdout.splitlines():
                if "libz3.so" not in line:
                    continue
                parts = line.split()
                if "=>" in parts:
                    index = parts.index("=>")
                    if index + 1 < len(parts):
                        candidates.append(parts[index + 1])
                elif parts:
                    candidates.append(parts[0])
    candidates.extend(
        [
            "/lib/x86_64-linux-gnu/libz3.so.4",
            "/usr/lib/x86_64-linux-gnu/libz3.so.4",
            "/usr/lib/x86_64-linux-gnu/libz3.so",
            "libz3.so.4",
            "libz3.so",
        ]
    )
    for candidate in candidates:
        if candidate.startswith("/") and not Path(candidate).is_file():
            continue
        try:
            library = ctypes.CDLL(candidate)
            major = ctypes.c_uint()
            minor = ctypes.c_uint()
            build = ctypes.c_uint()
            revision = ctypes.c_uint()
            library.Z3_get_version.argtypes = [
                ctypes.POINTER(ctypes.c_uint),
                ctypes.POINTER(ctypes.c_uint),
                ctypes.POINTER(ctypes.c_uint),
                ctypes.POINTER(ctypes.c_uint),
            ]
            library.Z3_get_version.restype = None
            library.Z3_get_version(
                ctypes.byref(major),
                ctypes.byref(minor),
                ctypes.byref(build),
                ctypes.byref(revision),
            )
            if major.value > 0:
                return (
                    f"{major.value}.{minor.value}.{build.value}",
                    [major.value, minor.value],
                    candidate,
                )
        except (OSError, AttributeError):
            continue
    header = Path("/usr/include/z3_version.h")
    if header.is_file():
        try:
            header_text = header.read_text(encoding="ascii", errors="replace")
            values = {}
            for name in ("Z3_MAJOR_VERSION", "Z3_MINOR_VERSION", "Z3_BUILD_NUMBER"):
                match = re.search(rf"^#define\s+{name}\s+(\d+)\s*$", header_text, re.M)
                if match:
                    values[name] = int(match.group(1))
            if len(values) == 3:
                return (
                    f"{values['Z3_MAJOR_VERSION']}.{values['Z3_MINOR_VERSION']}.{values['Z3_BUILD_NUMBER']}",
                    [values["Z3_MAJOR_VERSION"], values["Z3_MINOR_VERSION"]],
                    str(header),
                )
        except OSError:
            pass
    return None, None, None


def check_tools():
    alive_tv_env = os.environ.get("ALIVE_TV_BIN", "")
    if not alive_tv_env:
        print("formal-alive2: ALIVE_TV_BIN is not set", file=sys.stderr)
        return None, None, None, 2
    alive_tv = Path(alive_tv_env)
    if not alive_tv.is_file():
        print(f"formal-alive2: ALIVE_TV_BIN does not exist: {alive_tv_env}", file=sys.stderr)
        return None, None, None, 2
    if not os.access(alive_tv, os.X_OK):
        print(f"formal-alive2: ALIVE_TV_BIN is not executable: {alive_tv_env}", file=sys.stderr)
        return None, None, None, 2
    try:
        version_proc = subprocess.run(
            [str(alive_tv), "--version"],
            capture_output=True,
            text=True,
            timeout=30,
            stdin=subprocess.DEVNULL,
        )
    except (OSError, subprocess.TimeoutExpired) as error:
        print(f"formal-alive2: ALIVE_TV_BIN --version failed: {error}", file=sys.stderr)
        return None, None, None, 2
    version_output = (version_proc.stdout + version_proc.stderr).strip()
    if version_proc.returncode != 0:
        print(f"formal-alive2: ALIVE_TV_BIN --version exited {version_proc.returncode}", file=sys.stderr)
        return None, None, None, 2
    if not re.search(rf"(?<![0-9.]){re.escape(EXPECTED_LLVM_VERSION)}(?![0-9.])", version_output):
        print(
            f"formal-alive2: ALIVE_TV_BIN is not built with LLVM {EXPECTED_LLVM_VERSION}: {version_output}",
            file=sys.stderr,
        )
        return None, None, None, 2
    try:
        help_proc = subprocess.run(
            [str(alive_tv), "--help"],
            capture_output=True,
            text=True,
            timeout=30,
            stdin=subprocess.DEVNULL,
        )
    except (OSError, subprocess.TimeoutExpired) as error:
        print(f"formal-alive2: ALIVE_TV_BIN --help failed: {error}", file=sys.stderr)
        return None, None, None, 2
    help_output = help_proc.stdout + help_proc.stderr
    if help_proc.returncode != 0:
        print(f"formal-alive2: ALIVE_TV_BIN --help exited {help_proc.returncode}", file=sys.stderr)
        return None, None, None, 2
    if not any(line.strip() == EXPECTED_TOOL_RELEASE_LINE for line in help_output.splitlines()):
        print(
            f"formal-alive2: ALIVE_TV_BIN is not pinned {EXPECTED_TOOL_RELEASE}: {help_output.strip()[:200]}",
            file=sys.stderr,
        )
        return None, None, None, 2
    for required in ("--smt-to=", "--always-verify"):
        if required not in help_output:
            print(f"formal-alive2: ALIVE_TV_BIN does not support required option: {required}", file=sys.stderr)
            return None, None, None, 2
    z3_version, z3_pair, z3_library = detect_z3(alive_tv)
    if z3_version is None:
        print("formal-alive2: cannot determine the Z3 library version used by alive-tv", file=sys.stderr)
        return None, None, None, 2
    if z3_pair != EXPECTED_Z3_SERIES:
        print(
            f"formal-alive2: ALIVE_TV_BIN links Z3 {z3_version}, expected the 4.8 series",
            file=sys.stderr,
        )
        return None, None, None, 2

    zomc_env = os.environ.get("ZOMC_BIN", "")
    if not zomc_env:
        print("formal-alive2: ZOMC_BIN is not set", file=sys.stderr)
        return None, None, None, 2
    zomc = Path(zomc_env)
    if not zomc.is_file():
        print(f"formal-alive2: ZOMC_BIN does not exist: {zomc_env}", file=sys.stderr)
        return None, None, None, 2
    if not os.access(zomc, os.X_OK):
        print(f"formal-alive2: ZOMC_BIN is not executable: {zomc_env}", file=sys.stderr)
        return None, None, None, 2
    try:
        zomc_help = subprocess.run(
            [str(zomc), "--help"],
            capture_output=True,
            text=True,
            timeout=30,
            stdin=subprocess.DEVNULL,
        )
    except (OSError, subprocess.TimeoutExpired) as error:
        print(f"formal-alive2: ZOMC_BIN --help failed: {error}", file=sys.stderr)
        return None, None, None, 2
    if zomc_help.returncode != 0:
        print(f"formal-alive2: ZOMC_BIN --help exited {zomc_help.returncode}", file=sys.stderr)
        return None, None, None, 2

    patch_env = os.environ.get("PATCH_BIN", "") or shutil.which("patch")
    if not patch_env or not Path(patch_env).is_file():
        print("formal-alive2: patch tool is required for mutation runs", file=sys.stderr)
        return None, None, None, 2

    tool = {
        "name": "alive-tv",
        "release": EXPECTED_TOOL_RELEASE,
        "release_line": EXPECTED_TOOL_RELEASE_LINE,
        "binary": str(alive_tv),
        "binary_sha256": sha256_bytes(alive_tv.read_bytes()),
        "version_output": version_output,
        "z3_version": z3_version,
        "z3_library": z3_library,
        "llvm_version": EXPECTED_LLVM_VERSION,
    }
    zomc_info = {
        "binary": str(zomc),
        "binary_sha256": sha256_bytes(zomc.read_bytes()),
    }
    return tool, zomc_info, patch_env, 0


def normalize_type(text):
    return " ".join(text.split())


def find_matching_forward(text, start, open_char, close_char):
    depth = 0
    for index in range(start, len(text)):
        char = text[index]
        if char == open_char:
            depth += 1
        elif char == close_char:
            depth -= 1
            if depth == 0:
                return index
    return -1


def find_matching_backward(text, end, open_char, close_char):
    depth = 0
    for index in range(end, -1, -1):
        char = text[index]
        if char == close_char:
            depth += 1
        elif char == open_char:
            depth -= 1
            if depth == 0:
                return index
    return -1


TYPE_PATTERN = re.compile(
    r"(?:void|half|bfloat|float|double|x86_fp80|fp128|ppc_fp128|label|metadata|token|ptr|i[0-9]+)(?![A-Za-z0-9_])"
)


def parse_type_at(text, position):
    length = len(text)
    while position < length and text[position].isspace():
        position += 1
    if position >= length:
        return None, position
    char = text[position]
    if char in "{[<(":
        pairs = {"{": "}", "[": "]", "<": ">", "(": ")"}
        end = find_matching_forward(text, position, char, pairs[char])
        if end < 0:
            return None, position
        return normalize_type(text[position : end + 1]), end + 1
    match = TYPE_PATTERN.match(text, position)
    if match is None:
        return None, position
    return match.group(0), match.end()


def extract_trailing_type(text):
    stripped = text.rstrip()
    if not stripped:
        return None
    if stripped[-1] == "}":
        start = find_matching_backward(stripped, len(stripped) - 1, "{", "}")
        if start < 0:
            return None
        return normalize_type(stripped[start:])
    if stripped[-1] == "]":
        start = find_matching_backward(stripped, len(stripped) - 1, "[", "]")
        if start < 0:
            return None
        return normalize_type(stripped[start:])
    if stripped[-1] == ">":
        start = find_matching_backward(stripped, len(stripped) - 1, "<", ">")
        if start < 0:
            return None
        return normalize_type(stripped[start:])
    tokens = stripped.split()
    return tokens[-1] if tokens else None


def split_top_level(text):
    if not text.strip():
        return []
    parts = []
    current = []
    depth = 0
    for char in text:
        if char in "{[<(":
            depth += 1
        elif char in "}]>)":
            depth -= 1
        if char == "," and depth == 0:
            parts.append("".join(current))
            current = []
        else:
            current.append(char)
    if current or text.rstrip().endswith(","):
        parts.append("".join(current))
    return [part.strip() for part in parts if part.strip()]


LLVM_HEX_DIGITS = "0123456789abcdefABCDEF"
FORBIDDEN_IR_TOKENS = (
    "llvm.global_ctors",
    "llvm.global_dtors",
    ".init_array",
    ".fini_array",
    ".ctors",
    ".dtors",
    "__mod_init_func",
    "__mod_term_func",
    ".CRT$XC",
    ".CRT$XI",
)
LLVM_FORBIDDEN_GLOBAL_ATTRIBUTE_PATTERN = re.compile(
    r"(?<![A-Za-z0-9_.$-])"
    r"(section|comdat|partition|code_model|(?:sanitize|no_sanitize)_[A-Za-z0-9_]+|"
    r"externally_initialized|addrspace|thread_local)\b"
)


def strip_llvm_comment(line):
    output = []
    in_quote = False
    index = 0
    length = len(line)
    while index < length:
        char = line[index]
        if not in_quote:
            if char == ";":
                break
            if line.startswith("/*", index) or line.startswith("*/", index):
                raise ValueError("unexpected LLVM block comment")
            if char == '"':
                in_quote = True
            output.append(char)
            index += 1
            continue
        if char == '"':
            in_quote = False
            output.append(char)
            index += 1
            continue
        if char == "\\":
            if (
                index + 2 < length
                and line[index + 1] in LLVM_HEX_DIGITS
                and line[index + 2] in LLVM_HEX_DIGITS
            ):
                output.append(line[index : index + 3])
                index += 3
                continue
            if index + 1 < length and line[index + 1] == "\\":
                output.append(line[index : index + 2])
                index += 2
                continue
        output.append(char)
        index += 1
    if in_quote:
        raise ValueError("unterminated LLVM quoted string")
    return "".join(output).rstrip()


def decode_llvm_quoted_strings(text):
    output = []
    in_quote = False
    index = 0
    length = len(text)
    while index < length:
        char = text[index]
        if not in_quote:
            if char == '"':
                in_quote = True
            output.append(char)
            index += 1
            continue
        if char == '"':
            in_quote = False
            output.append(char)
            index += 1
            continue
        if char == "\\":
            if (
                index + 2 < length
                and text[index + 1] in LLVM_HEX_DIGITS
                and text[index + 2] in LLVM_HEX_DIGITS
            ):
                output.append(chr(int(text[index + 1 : index + 3], 16)))
                index += 3
                continue
            if index + 1 < length and text[index + 1] == "\\":
                output.append("\\")
                index += 2
                continue
        output.append(char)
        index += 1
    if in_quote:
        raise ValueError("unterminated LLVM quoted string")
    return "".join(output)


def mask_llvm_quoted_strings(text):
    output = []
    in_quote = False
    index = 0
    length = len(text)
    while index < length:
        char = text[index]
        if not in_quote:
            output.append(char)
            if char == '"':
                in_quote = True
            index += 1
            continue
        if char == '"':
            output.append(char)
            in_quote = False
            index += 1
            continue
        if char == "\\":
            if (
                index + 2 < length
                and text[index + 1] in LLVM_HEX_DIGITS
                and text[index + 2] in LLVM_HEX_DIGITS
            ):
                index += 3
                continue
            if index + 1 < length and text[index + 1] == "\\":
                index += 2
                continue
        index += 1
    if in_quote:
        raise ValueError("unterminated LLVM quoted string")
    return "".join(output)


def forbidden_ir_token_errors(location, stripped_text, decoded_text):
    errors = []
    for token in FORBIDDEN_IR_TOKENS:
        if token in stripped_text:
            errors.append(f"{location} contains forbidden token {token}")
        elif token in decoded_text:
            errors.append(f"{location} contains forbidden escaped token {token}")
    return errors


def parse_define_line(line):
    stripped = strip_llvm_comment(line)
    if not stripped.startswith("define "):
        return None
    header = stripped[len("define ") :].strip()
    brace = header.rfind("{")
    if brace >= 0:
        header = header[:brace].rstrip()
    match = re.search(rf"@({GLOBAL_NAME_PATTERN})\s*\(", header)
    if match is None:
        raise ValueError(f"cannot parse define header: {line}")
    name = match.group(1)
    open_index = match.end() - 1
    close_index = find_matching_forward(header, open_index, "(", ")")
    if close_index < 0:
        raise ValueError(f"unclosed parameter list in define: {line}")
    params_text = header[open_index + 1 : close_index]
    params = []
    for part in split_top_level(params_text):
        if part == "...":
            raise ValueError("variadic not supported in the admitted alive2 slice")
        param_type, _ = parse_type_at(part, 0)
        if param_type is None:
            raise ValueError(f"cannot parse parameter type in {name}: {part}")
        params.append(param_type)
    pre = header[: match.start()].rstrip()
    return_type = extract_trailing_type(pre)
    if return_type is None:
        raise ValueError(f"cannot parse return type in {name}")
    signature = f"{return_type}({','.join(params)})"
    return name, signature


def parse_module_functions(text):
    functions = {}
    for line in text.splitlines():
        if line.startswith("define "):
            parsed = parse_define_line(line)
            if parsed is None:
                continue
            name, signature = parsed
            if name in functions:
                raise ValueError(f"duplicate define: {name}")
            functions[name] = signature
    return functions


def parse_module_triple(text):
    match = re.search(r'^target triple = "([^"]+)"\s*$', text, re.M)
    return match.group(1) if match else None


GLOBAL_NAME_PATTERN = r'(?:[A-Za-z0-9_.$-]+|"(?:\\.|[^"\\])*")'


def parse_compiler_string_global(line):
    try:
        stripped = strip_llvm_comment(line)
    except ValueError:
        return None
    match = re.match(r"^@(\.str(?:\.[0-9]+)?)\s*=\s*(.*)$", stripped)
    if match is None:
        return None
    name, rest = match.group(1), match.group(2)
    try:
        masked_rest = mask_llvm_quoted_strings(rest)
    except ValueError:
        return None
    if LLVM_FORBIDDEN_GLOBAL_ATTRIBUTE_PATTERN.search(masked_rest):
        return None
    tokens = masked_rest.split()
    linkage = None
    storage_class = None
    index = 0
    while index < len(tokens):
        token = tokens[index]
        if token in ("private", "internal"):
            if linkage is not None:
                return None
            linkage = token
            index += 1
            continue
        if token in SOURCE_GLOBAL_LINKAGES or token in ("dso_local", "dso_preemptable"):
            return None
        if token in ("unnamed_addr", "local_unnamed_addr"):
            index += 1
            continue
        if token in ("constant", "global"):
            storage_class = token
            index += 1
            break
        return None
    if linkage is None or storage_class != "constant":
        return None
    if not " ".join(tokens[index:]):
        return None
    return name, linkage


def compiler_string_globals(text):
    names = {}
    try:
        no_comments = "\n".join(strip_llvm_comment(line) for line in text.splitlines())
    except ValueError:
        return {}
    for line in no_comments.splitlines():
        stripped = line.strip()
        if not stripped.startswith("@"):
            continue
        parsed = parse_compiler_string_global(line)
        if parsed is None:
            continue
        name, linkage = parsed
        if name in names:
            return {}
        names[name] = linkage
    return names


def parse_module_symbols(text):
    no_comments = "\n".join(strip_llvm_comment(line) for line in text.splitlines())
    declared = set()
    module_globals = {}
    global_refs = set()
    for line in no_comments.splitlines():
        stripped = line.strip()
        if not stripped:
            continue
        if stripped.startswith("declare "):
            match = re.search(rf"@({GLOBAL_NAME_PATTERN})\s*\(", stripped)
            if match is None:
                raise ValueError(f"cannot parse declare: {stripped}")
            declared.add(match.group(1))
            continue
        if stripped.startswith("@"):
            match = re.match(rf"^@({GLOBAL_NAME_PATTERN})\s*=\s*(.*)$", stripped)
            if match is None:
                raise ValueError(f"cannot parse module global: {stripped}")
            name, rest = match.group(1), match.group(2)
            if name in module_globals:
                raise ValueError(f"duplicate module global definition: {name}")
            module_globals[name] = rest
            for reference in re.finditer(rf"@({GLOBAL_NAME_PATTERN})", rest):
                global_refs.add(reference.group(1))
            continue
        if stripped.startswith("define "):
            match = re.search(rf"@({GLOBAL_NAME_PATTERN})\s*\(", stripped)
            if match is None:
                raise ValueError(f"cannot parse define: {stripped}")
            remainder = stripped[match.end() :]
            for reference in re.finditer(rf"@({GLOBAL_NAME_PATTERN})", remainder):
                global_refs.add(reference.group(1))
            continue
        for reference in re.finditer(rf"@({GLOBAL_NAME_PATTERN})", stripped):
            global_refs.add(reference.group(1))
    called = set()
    for pattern in (
        rf"\bcall\b[^\n]*?@({GLOBAL_NAME_PATTERN})\s*\(",
        rf"\binvoke\b[^\n]*?@({GLOBAL_NAME_PATTERN})\s*\(",
    ):
        for match in re.finditer(pattern, no_comments):
            called.add(match.group(1))
    return declared, called, module_globals, global_refs


def parse_alive2_output(text):
    summary_marker_count = len(re.findall(r"(?m)^Summary:\s*$", text))
    if summary_marker_count != 1:
        return None, "missing or ambiguous Summary marker"
    counts = {}
    for key, pattern in SUMMARY_PATTERNS.items():
        matches = re.findall(pattern, text)
        if len(matches) != 1:
            return None, f"missing or ambiguous Summary count: {key}"
        counts[key] = int(matches[0])
    pre_summary = text.split("Summary:", 1)[0]
    raw_segments = re.split(r"(?m)^-{40}\s*$", pre_summary)
    functions = []
    seen = set()
    for segment in raw_segments:
        if not segment.strip():
            continue
        define_names = re.findall(
            r"(?m)^define\s+.*?@([A-Za-z0-9_.$-]+)\s*\(", segment
        )
        if not define_names:
            return None, "transformation segment has no function definition"
        if len(set(define_names)) != 1:
            return None, f"transformation segment mixes functions: {sorted(set(define_names))}"
        name = define_names[0]
        if name in seen:
            return None, f"duplicate transformation output for {name}"
        seen.add(name)
        if "Transformation seems to be correct!" in segment:
            verdict = "correct"
        elif "Transformation doesn't verify!" in segment:
            verdict = "incorrect"
        elif "ERROR: Timeout" in segment:
            verdict = "failed-to-prove"
        elif "ERROR:" in segment:
            verdict = "error"
        else:
            verdict = "unknown"
        functions.append(
            {
                "function": name,
                "verdict": verdict,
                "has_error": "ERROR:" in segment,
                "has_example": "Example:" in segment,
            }
        )
    return {"counts": counts, "functions": functions, "counterexample_logged": "ERROR:" in text and "Example:" in text}, None


def mutation_kill_gate(parsed, mutation):
    """Classify a mutation verdict, failing closed on inconclusive runs.

    A nonzero ``failed_to_prove`` count invalidates the kill even when the
    report also prints an incorrect transformation and a counterexample,
    because the validator did not complete the equivalence proof.
    """

    counts = parsed["counts"]
    if counts["alive2_errors"] != 0:
        return "invalid", (
            f"alive2_errors={counts['alive2_errors']}; invalid mutation harness"
        )
    if counts["failed_to_prove"] != 0:
        return "invalid", (
            f"failed_to_prove={counts['failed_to_prove']}; mutation verdict is "
            "inconclusive"
        )
    if counts["incorrect"] < mutation["expect_incorrect_min"]:
        return "survived", (
            f"incorrect={counts['incorrect']} below expected minimum "
            f"{mutation['expect_incorrect_min']}"
        )
    if not parsed["counterexample_logged"]:
        return "invalid", "incorrect result without logged counterexample"
    return "killed", None


def parse_patch_stem(name):
    return Path(name).stem


def harness_modules(harness):
    if "extra_modules" in harness:
        specs = [
            {
                "name": harness["module"],
                "entries": harness["entries"],
                "globals": harness.get("globals", {}),
                "primary": True,
            }
        ]
        for extra in harness["extra_modules"]:
            specs.append(
                {
                    "name": extra["module"],
                    "entries": extra["entries"],
                    "globals": extra["globals"],
                    "primary": False,
                }
            )
        return specs
    return [
        {
            "name": "",
            "entries": harness["entries"],
            "globals": harness.get("globals", {}),
            "primary": True,
        }
    ]


def module_label(hid, module_name):
    return f"{hid}/{module_name}" if module_name else hid


def compile_harness(zomc_bin, harness, tier_name, bounds, output_dir, logs_dir, compile_timeout):
    hid = harness["id"]
    package_root = output_dir / "work" / hid / "package"
    source_dir = package_root / "src"
    source_dir.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(CORPUS_DIR / harness["harness"], source_dir / "main.zom")
    multi_module = "extra_modules" in harness
    module_specs = harness_modules(harness)
    if multi_module:
        for extra in harness["extra_modules"]:
            shutil.copyfile(
                CORPUS_DIR / extra["source"], source_dir / extra["file"]
            )
    (package_root / "Zom.toml").write_text(
        '[package]\nname = "alive2"\nversion = "0.1.0"\nedition = "2026"\n\n'
        '[[bin]]\nname = "alive2"\npath = "src/main.zom"\n',
        encoding="ascii",
    )
    ll_records = {}
    ll_paths = {}
    for opt in bounds["opt_levels"]:
        log_name = f"{hid}-{tier_name}-compile{opt}.log"
        log_path = logs_dir / log_name
        if multi_module:
            ir_dir = output_dir / "work" / hid / f"modules{opt}"
            ir_dir.mkdir(parents=True, exist_ok=True)
            command = [
                str(zomc_bin),
                "compile",
                "--manifest-path",
                str(package_root / "Zom.toml"),
                "--package",
                "alive2",
                "--bin",
                "alive2",
                "--emit=llvm-ir",
                opt,
                "--target",
                bounds["target_triple"],
                "-o",
                str(ir_dir),
            ]
        else:
            ll_path = output_dir / "work" / hid / f"module{opt}.ll"
            command = [
                str(zomc_bin),
                "compile",
                "--manifest-path",
                str(package_root / "Zom.toml"),
                "--package",
                "alive2",
                "--bin",
                "alive2",
                "--emit=llvm-ir",
                opt,
                "--target",
                bounds["target_triple"],
                "-o",
                str(ll_path),
            ]
        try:
            proc = subprocess.run(
                command,
                cwd=str(package_root),
                capture_output=True,
                text=True,
                timeout=compile_timeout,
                stdin=subprocess.DEVNULL,
            )
        except (OSError, subprocess.TimeoutExpired) as error:
            log_path.write_text(f"compile invocation failed: {error}\n", encoding="ascii")
            return None, None, f"{hid} {opt}: compile invocation failed: {error}"
        output = proc.stdout + proc.stderr
        log_path.write_text(output, encoding="ascii", errors="replace")
        if proc.returncode != 0:
            return None, None, f"{hid} {opt}: zomc compile exited {proc.returncode}"
        if multi_module:
            expected_names = {f"{spec['name']}.ll" for spec in module_specs}
            actual_names = {path.name for path in ir_dir.glob("*.ll")}
            if actual_names != expected_names:
                return (
                    None,
                    None,
                    f"{hid} {opt}: emitted module IR files {sorted(actual_names)} "
                    f"do not match manifest modules {sorted(expected_names)}",
                )
            ll_paths[opt] = {}
            ll_records[opt] = {}
            for spec in module_specs:
                path = ir_dir / f"{spec['name']}.ll"
                if not path.is_file():
                    return None, None, f"{hid} {opt}: zomc did not create {path.name}"
                data = path.read_bytes()
                if not data:
                    return None, None, f"{hid} {opt}: emitted LLVM IR is empty: {path.name}"
                ll_paths[opt][spec["name"]] = path
                ll_records[opt][spec["name"]] = {
                    "sha256": sha256_bytes(data),
                    "log": f"logs/{log_name}",
                }
        else:
            ll_path = output_dir / "work" / hid / f"module{opt}.ll"
            if not ll_path.is_file():
                return None, None, f"{hid} {opt}: zomc did not create {ll_path.name}"
            data = ll_path.read_bytes()
            if not data:
                return None, None, f"{hid} {opt}: emitted LLVM IR is empty"
            ll_paths[opt] = {"": ll_path}
            ll_records[opt] = {
                "sha256": sha256_bytes(data),
                "log": f"logs/{log_name}",
            }
    return ll_paths, ll_records, None


def build_function_records(harness, functions, entries_map):
    records = []
    for name in sorted(functions.keys()):
        records.append(
            {
                "function": name,
                "source": entries_map.get(name, ""),
                "signature": functions[name],
            }
        )
    return records


def validate_modules(harness, ll_paths):
    hid = harness["id"]
    target = harness["target"]
    module_specs = harness_modules(harness)
    modules = {}
    errors = []
    for opt, module_paths in ll_paths.items():
        modules[opt] = {}
        for spec in module_specs:
            module_name = spec["name"]
            label = module_label(hid, module_name)
            ll_path = module_paths[module_name]
            try:
                text = ll_path.read_text(encoding="ascii", errors="strict")
                functions = parse_module_functions(text)
                triple = parse_module_triple(text)
                declared, called, module_globals, global_refs = parse_module_symbols(text)
            except (UnicodeDecodeError, ValueError, OSError) as error:
                errors.append(f"{label} {opt}: IR parse failure: {error}")
                continue
            if triple != target:
                errors.append(f"{label} {opt}: target triple is {triple}, expected {target}")
            modules[opt][module_name] = {
                "functions": functions,
                "declared": declared,
                "called": called,
                "globals": module_globals,
                "global_refs": global_refs,
                "compiler_string_globals": compiler_string_globals(text),
                "defined": set(functions.keys()),
                "text": text,
            }

    if len(modules) != len(ll_paths):
        return modules, errors
    opt_levels = list(ll_paths.keys())
    base_opt = opt_levels[0]
    for spec in module_specs:
        module_name = spec["name"]
        label = module_label(hid, module_name)
        entries_map = {entry["function"]: entry["source"] for entry in spec["entries"]}
        base_module = modules[base_opt].get(module_name)
        if base_module is None:
            continue
        base_functions = base_module["functions"]
        if set(entries_map.keys()) != set(base_functions.keys()):
            missing = sorted(set(entries_map.keys()) - set(base_functions.keys()))
            extra = sorted(set(base_functions.keys()) - set(entries_map.keys()))
            errors.append(
                f"{label}: manifest entries do not match {base_opt} define set "
                f"(missing={missing}, extra={extra})"
            )
        for opt in opt_levels[1:]:
            other_module = modules[opt].get(module_name)
            if other_module is None:
                continue
            other = other_module["functions"]
            if set(other.keys()) != set(base_functions.keys()):
                errors.append(
                    f"{label}: define function set differs between {base_opt} and {opt}"
                )
            for name in sorted(set(other.keys()) & set(base_functions.keys())):
                if other[name] != base_functions[name]:
                    errors.append(
                        f"{label}: signature mismatch for {name} between {base_opt} "
                        f"({base_functions[name]}) and {opt} ({other[name]})"
                    )

    allow = harness.get("tcb_allowlist", {})
    prefixes = allow.get("intrinsic_prefixes", [])
    runtime_symbols = set(allow.get("runtime_symbols", []))
    for opt, opt_modules in modules.items():
        for spec in module_specs:
            module_name = spec["name"]
            module = opt_modules.get(module_name)
            if module is None:
                continue
            label = module_label(hid, module_name)
            expected_globals = {
                entry["symbol"]
                for entry in spec.get("globals", {}).get(opt, [])
                if isinstance(entry, dict) and isinstance(entry.get("symbol"), str)
            }
            compiler_strings = set(module["compiler_string_globals"])
            external_symbols = (
                set(module["declared"])
                | (module["called"] - module["defined"])
                | (set(module["globals"]) - compiler_strings)
                | (module["global_refs"] - module["defined"] - compiler_strings)
            )
            for symbol in sorted(external_symbols):
                allowed = (
                    symbol in expected_globals
                    or symbol in runtime_symbols
                    or any(symbol.startswith(prefix) for prefix in prefixes)
                )
                if not allowed:
                    errors.append(
                        f"{label} {opt}: external symbol @{symbol} is outside the "
                        "manifest TCB allowlist"
                    )
    for opt, module_paths in ll_paths.items():
        for spec in module_specs:
            module_name = spec["name"]
            ll_path = module_paths[module_name]
            try:
                text = ll_path.read_text(encoding="ascii", errors="strict")
            except (UnicodeDecodeError, OSError) as error:
                errors.append(
                    f"{module_label(hid, module_name)} {opt}: IR read failure: {error}"
                )
                continue
            view = {
                "id": module_label(hid, module_name),
                "globals": spec["globals"],
                "tcb_allowlist": harness.get("tcb_allowlist", {}),
            }
            errors.extend(source_ir_guard_errors(view["id"], opt, text, view))
    return modules, errors

SOURCE_GLOBAL_FIELDS = ("alignment", "linkage", "visibility", "storage_class")
SOURCE_GLOBAL_LINKAGES = {
    "private", "internal", "external", "available_externally", "linkonce", "weak",
    "common", "appending", "extern_weak", "linkonce_odr", "weak_odr",
}
SOURCE_GLOBAL_VISIBILITIES = {"default", "hidden", "protected"}
SOURCE_GLOBAL_ALLOWED_PREFIX_TOKENS = {"unnamed_addr", "local_unnamed_addr"}


def module_construct_errors(location, stripped_text):
    masked_text = mask_llvm_quoted_strings(stripped_text)
    errors = []
    for line_number, line in enumerate(masked_text.splitlines(), 1):
        stripped = line.strip()
        if re.match(r"^module\s+asm\b", stripped):
            errors.append(
                f"{location} contains module asm at line {line_number}"
            )
        elif re.match(r"^\$[^\s=]+\s*=\s*comdat\b", stripped):
            errors.append(
                f"{location} contains comdat declaration at line {line_number}"
            )
    return errors


def parse_source_global_line(line):
    try:
        stripped = strip_llvm_comment(line)
    except ValueError:
        return None
    match = re.match(r"^@([A-Za-z0-9_.$-]+)\s*=\s*(.*)$", stripped)
    if match is None:
        return None
    name, rest = match.group(1), match.group(2)
    try:
        masked_rest = mask_llvm_quoted_strings(rest)
    except ValueError:
        return None
    tokens = masked_rest.split()
    linkage = None
    visibility = None
    storage_class = None
    index = 0
    while index < len(tokens):
        token = tokens[index]
        if token in SOURCE_GLOBAL_LINKAGES:
            if linkage is not None:
                return name, None, f"source global @{name} repeats a linkage attribute"
            linkage = token
            index += 1
            continue
        if token in SOURCE_GLOBAL_VISIBILITIES:
            if visibility is not None:
                return name, None, f"source global @{name} repeats a visibility attribute"
            visibility = token
            index += 1
            continue
        if token in SOURCE_GLOBAL_ALLOWED_PREFIX_TOKENS:
            index += 1
            continue
        if token in ("constant", "global"):
            storage_class = token
            index += 1
            break
        return name, None, f"source global @{name} has an unsupported attribute {token}"
    if storage_class is None:
        return name, None, f"source global @{name} has no storage class"
    if storage_class not in ("constant", "global"):
        return name, None, f"source global @{name} has an unsupported storage class {storage_class}"
    remainder = " ".join(tokens[index:])
    if LLVM_FORBIDDEN_GLOBAL_ATTRIBUTE_PATTERN.search(remainder):
        return name, None, f"source global @{name} has a forbidden attribute"
    alignments = re.findall(r",\s*align\s+([0-9]+)\b", remainder)
    if len(alignments) != 1:
        return name, None, f"source global @{name} has no unique alignment"
    if linkage in (None, "external"):
        linkage = "external"
    if visibility is None:
        visibility = "default"
    return name, {
        "symbol": name,
        "alignment": int(alignments[0]),
        "linkage": linkage,
        "visibility": visibility,
        "storage_class": storage_class,
    }, None


def source_ir_guard_errors(hid, opt, text, harness):
    errors = []
    declared_globals = harness.get("globals", {}) if isinstance(harness, dict) else {}
    if not isinstance(declared_globals, dict):
        declared_globals = {}
    expected = {
        entry["symbol"]: entry
        for entry in declared_globals.get(opt, [])
        if isinstance(entry, dict) and isinstance(entry.get("symbol"), str)
    }
    try:
        no_comments = "\n".join(strip_llvm_comment(line) for line in text.splitlines())
        decoded_text = decode_llvm_quoted_strings(no_comments)
    except ValueError as error:
        return [f"{hid} {opt}: IR comment or string parse failure: {error}"]
    if re.search(r"\bundef\b", no_comments):
        errors.append(f"{hid} {opt}: source IR contains undef")
    if re.search(r"\bpoison\b", no_comments):
        errors.append(f"{hid} {opt}: source IR contains poison")
    errors.extend(
        forbidden_ir_token_errors(
            f"{hid} {opt}: source IR", no_comments, decoded_text
        )
    )
    errors.extend(
        module_construct_errors(f"{hid} {opt}: source IR", no_comments)
    )
    compiler_strings = set(compiler_string_globals(text))
    seen = set()
    for line in no_comments.splitlines():
        stripped = line.strip()
        if not stripped.startswith("@"):
            continue
        parsed = parse_source_global_line(line)
        if parsed is None:
            errors.append(f"{hid} {opt}: cannot parse source global: {stripped}")
            continue
        name, metadata, error = parsed
        if name.startswith("zom.global") and re.fullmatch(
            r"zom\.global\.[0-9a-f]{64}", name
        ) is None:
            errors.append(f"{hid} {opt}: malformed source global symbol @{name}")
            seen.add(name)
            continue
        if name in seen:
            errors.append(f"{hid} {opt}: duplicate source global @{name}")
            continue
        seen.add(name)
        if name not in expected:
            if name in compiler_strings:
                continue
            errors.append(f"{hid} {opt}: unexpected source global @{name}")
            continue
        if error is not None:
            errors.append(f"{hid} {opt}: {error}")
            continue
        want = expected[name]
        for field in SOURCE_GLOBAL_FIELDS:
            if metadata.get(field) != want.get(field):
                errors.append(
                    f"{hid} {opt}: source global @{name} {field} is "
                    f"{metadata.get(field)!r}, expected {want.get(field)!r}"
                )
    for name in sorted(set(expected) - seen):
        errors.append(f"{hid} {opt}: missing source global @{name}")
    allow = harness.get("tcb_allowlist", {}) if isinstance(harness, dict) else {}
    prefixes = allow.get("intrinsic_prefixes", []) if isinstance(allow, dict) else []
    runtime_symbols = set(allow.get("runtime_symbols", [])) if isinstance(allow, dict) else set()
    try:
        defined_functions = set(parse_module_functions(text).keys())
        _, _, _, global_refs = parse_module_symbols(text)
    except ValueError as parse_error:
        errors.append(f"{hid} {opt}: IR symbol parse failure: {parse_error}")
        return errors
    for symbol in sorted(global_refs):
        if symbol in expected or symbol in defined_functions or symbol in runtime_symbols:
            continue
        if symbol in compiler_strings:
            continue
        if any(symbol.startswith(prefix) for prefix in prefixes):
            continue
        errors.append(
            f"{hid} {opt}: global reference @{symbol} is outside the manifest TCB allowlist"
        )
    return errors


def self_test_ir_guards():
    digest = "a" * 64
    symbol = f"zom.global.{digest}"
    expected = [
        {
            "symbol": symbol,
            "alignment": 4,
            "linkage": "internal",
            "visibility": "default",
            "storage_class": "constant",
        }
    ]
    harness = {
        "id": "self-test",
        "target": "x86_64-unknown-linux-gnu",
        "tcb_allowlist": {"intrinsic_prefixes": ["llvm."], "runtime_symbols": []},
        "globals": {"-O0": expected, "-O2": expected},
    }
    function_text = (
        'target triple = "x86_64-unknown-linux-gnu"\n'
        "define i32 @zom.function.0(i32 %0) {\n"
        "entry:\n"
        "  %add = add i32 %0, 1\n"
        "  ret i32 %add\n"
        "}\n"
    )
    global_line = f"@{symbol} = internal constant i32 17, align 4\n"
    valid = function_text + global_line
    if source_ir_guard_errors("self-test", "-O0", valid, harness):
        print("formal-alive2: negative self-test valid IR rejected", file=sys.stderr)
        return 1
    for label, prefix in (
        ("unnamed-addr", "unnamed_addr"),
        ("local-unnamed-addr", "local_unnamed_addr"),
    ):
        prefixed_text = (
            function_text
            + f"@{symbol} = internal {prefix} constant i32 17, align 4\n"
        )
        if source_ir_guard_errors("self-test", "-O0", prefixed_text, harness):
            print(
                f"formal-alive2: positive self-test {label} expected global rejected",
                file=sys.stderr,
            )
            return 1
        if validate_mutated_target(harness, valid, prefixed_text) is not None:
            print(
                f"formal-alive2: positive self-test mutated {label} expected global rejected",
                file=sys.stderr,
            )
            return 1
        print(f"positive self-test: {label} expected global accepted")
    writable_symbol = f"zom.global.{'d' * 64}"
    writable_expected = [
        {
            "symbol": writable_symbol,
            "alignment": 4,
            "linkage": "internal",
            "visibility": "default",
            "storage_class": "global",
        }
    ]
    writable_harness = {
        "id": "self-test",
        "target": "x86_64-unknown-linux-gnu",
        "tcb_allowlist": {"intrinsic_prefixes": ["llvm."], "runtime_symbols": []},
        "globals": {"-O0": writable_expected},
    }
    writable_line = (
        f"@{writable_symbol} = internal unnamed_addr global i32 0, align 4\n"
    )
    writable_valid = function_text + writable_line
    if source_ir_guard_errors("self-test", "-O0", writable_valid, writable_harness):
        print(
            "formal-alive2: positive self-test writable module global rejected",
            file=sys.stderr,
        )
        return 1
    if (
        validate_mutated_target(
            writable_harness, writable_valid, writable_valid, "-O0"
        )
        is not None
    ):
        print(
            "formal-alive2: positive self-test mutated writable module global rejected",
            file=sys.stderr,
        )
        return 1
    print("positive self-test: writable-module-global accepted")
    for label, snippet in (
        ("wrong-storage-class", f"@{writable_symbol} = internal constant i32 0, align 4\n"),
        (
            "writable-section",
            f'@{writable_symbol} = internal global i32 0, align 4, section ".init_array"\n',
        ),
        (
            "writable-section-hex",
            f'@{writable_symbol} = internal global i32 0, align 4, section "\\2einit_array"\n',
        ),
        (
            "writable-comdat",
            "@w = comdat any\n"
            f"@{writable_symbol} = internal global i32 0, align 4, comdat($w)\n",
        ),
    ):
        if not source_ir_guard_errors(
            "self-test", "-O0", function_text + snippet, writable_harness
        ):
            print(
                f"formal-alive2: negative self-test failed to reject writable {label}",
                file=sys.stderr,
            )
            return 1
        if (
            validate_mutated_target(
                writable_harness, writable_valid, function_text + snippet, "-O0"
            )
            is None
        ):
            print(
                f"formal-alive2: negative self-test failed to reject mutated writable {label}",
                file=sys.stderr,
            )
            return 1
        print(f"negative self-test: writable-{label}: rejected")
    cases = (
        ("undef", "  %x = add i32 undef, 1\n"),
        ("poison", "  %x = add i32 poison, 1\n"),
        ("init-array", "@zom.array = global [1 x ptr] zeroinitializer, section \".init_array\"\n"),
        ("global-ctors", "@llvm.global_ctors = appending global [0 x {}] []\n"),
        ("mod-init-func", "@__mod_init_func = global [1 x ptr] zeroinitializer\n"),
        ("symbol", "@zom.global.short = internal constant i32 17\n"),
        ("constant", f"@{symbol} = internal global i32 17, align 4\n"),
        ("alignment-one", f"@{symbol} = internal constant i32 17, align 1\n"),
        ("alignment-eight", f"@{symbol} = internal constant i32 17, align 8\n"),
        ("linkage-private", f"@{symbol} = private constant i32 17, align 4\n"),
        ("visibility-hidden", f"@{symbol} = internal hidden constant i32 17, align 4\n"),
        ("missing-alignment", f"@{symbol} = internal constant i32 17\n"),
        (
            "extra-global",
            f"@zom.global.{'b' * 64} = internal constant i32 17, align 4\n",
        ),
    )
    for label, snippet in cases:
        if source_ir_guard_errors("self-test", "-O0", function_text + snippet, harness):
            print(f"negative self-test: {label}: rejected")
            continue
        print(f"formal-alive2: negative self-test failed to reject {label}", file=sys.stderr)
        return 1
    if not source_ir_guard_errors("self-test", "-O0", function_text, harness):
        print("formal-alive2: negative self-test failed to reject missing-global", file=sys.stderr)
        return 1
    print("negative self-test: missing-global: rejected")
    external_symbol = f"zom.global.{'c' * 64}"
    external_expected = [
        {
            "symbol": external_symbol,
            "alignment": 4,
            "linkage": "external",
            "visibility": "default",
            "storage_class": "constant",
        }
    ]
    external_harness = {
        "id": "self-test",
        "target": "x86_64-unknown-linux-gnu",
        "tcb_allowlist": {"intrinsic_prefixes": ["llvm."], "runtime_symbols": []},
        "globals": {"-O0": external_expected, "-O2": external_expected},
    }
    external_valid = function_text + f"@{external_symbol} = external constant i32, align 4\n"
    if source_ir_guard_errors("self-test", "-O0", external_valid, external_harness):
        print("formal-alive2: negative self-test valid external IR rejected", file=sys.stderr)
        return 1
    external_wrong_linkage = (
        function_text + f"@{external_symbol} = internal constant i32, align 4\n"
    )
    if not source_ir_guard_errors(
        "self-test", "-O0", external_wrong_linkage, external_harness
    ):
        print(
            "formal-alive2: negative self-test failed to reject external linkage mismatch",
            file=sys.stderr,
        )
        return 1
    print("negative self-test: external-global-linkage-mismatch: rejected")
    expected_mismatch = function_text + f"@{symbol} = internal constant i32 17, align 1\n"
    mutated_harness = dict(harness)
    mutated_harness["globals"] = {"-O2": expected}
    error = validate_mutated_target(mutated_harness, valid, expected_mismatch)
    if error is None:
        print(
            "formal-alive2: negative self-test failed to reject mutated target global",
            file=sys.stderr,
        )
        return 1
    print("negative self-test: mutated-target-global: rejected")
    evil_global = "@evil = external global i32, align 4\n"
    evil_function = (
        'target triple = "x86_64-unknown-linux-gnu"\n'
        "define i32 @zom.function.0(i32 %0) {\n"
        "entry:\n"
        "  %value = load i32, ptr @evil, align 4\n"
        "  ret i32 %value\n"
        "}\n"
    )
    try:
        _, _, parsed_globals, parsed_refs = parse_module_symbols(evil_function + evil_global)
    except ValueError as parse_error:
        print(
            f"formal-alive2: negative self-test failed to parse external global: {parse_error}",
            file=sys.stderr,
        )
        return 1
    if "evil" not in parsed_globals or "evil" not in parsed_refs:
        print(
            "formal-alive2: negative self-test did not parse @evil global definition/reference",
            file=sys.stderr,
        )
        return 1
    if not source_ir_guard_errors(
        "self-test", "-O0", evil_function + evil_global, harness
    ):
        print(
            "formal-alive2: negative self-test failed to reject @evil external global",
            file=sys.stderr,
        )
        return 1
    print("negative self-test: external-global-symbol: rejected")
    if validate_mutated_target(harness, valid, evil_function + global_line) is None:
        print(
            "formal-alive2: negative self-test failed to reject mutated @evil global",
            file=sys.stderr,
        )
        return 1
    print("negative self-test: mutated-target-external-global: rejected")
    unauthorized_global = f"@zom.global.{'b' * 64} = internal constant i32 17, align 4\n"
    if validate_mutated_target(harness, valid, function_text + unauthorized_global) is None:
        print(
            "formal-alive2: negative self-test failed to reject mutated unauthorized global",
            file=sys.stderr,
        )
        return 1
    print("negative self-test: mutated-target-unauthorized-global: rejected")
    string_harness = dict(harness)
    string_harness["globals"] = {"-O0": [], "-O2": []}
    string_constants = (
        '@.str = private constant [9 x i8] c"main.zom\\00"\n'
        '@.str.1 = private unnamed_addr constant [9 x i8] c"main.zom\\00"\n'
        '@.str.2 = internal constant [5 x i8] c"boom\\00"\n'
        '@.str.3 = private constant [1 x i8] c"\\\\"\n'
        '@.str.4 = private constant [2 x i8] c";\\00"\n'
        '@.str.5 = private constant [3 x i8] c"/*\\00"\n'
    )
    string_function = (
        'target triple = "x86_64-unknown-linux-gnu"\n'
        + string_constants
        + "define i32 @zom.function.0(i32 %0) {\n"
        "entry:\n"
        "  %p = ptrtoint ptr @.str to i64\n"
        "  %q = ptrtoint ptr @.str.1 to i64\n"
        "  %r = ptrtoint ptr @.str.2 to i64\n"
        "  %s = ptrtoint ptr @.str.3 to i64\n"
        "  %t = ptrtoint ptr @.str.4 to i64\n"
        "  %u = ptrtoint ptr @.str.5 to i64\n"
        "  %add = add i32 %0, 1\n"
        "  ret i32 %add\n"
        "}\n"
    )
    if source_ir_guard_errors("self-test", "-O0", string_function, string_harness):
        print(
            "formal-alive2: positive self-test compiler string globals rejected",
            file=sys.stderr,
        )
        return 1
    if validate_mutated_target(string_harness, string_function, string_function) is not None:
        print(
            "formal-alive2: positive self-test mutated target compiler strings rejected",
            file=sys.stderr,
        )
        return 1
    print("positive self-test: private compiler string constants accepted")
    compiler_string_cases = (
        (
            "compiler-string-external",
            '@.str = external constant [9 x i8] c"main.zom\\00"\n',
        ),
        (
            "compiler-string-mutable",
            '@.str = private global [9 x i8] c"main.zom\\00"\n',
        ),
        (
            "compiler-string-dso-local",
            '@.str = dso_local constant [9 x i8] c"main.zom\\00"\n',
        ),
        (
            "compiler-string-section-hex",
            '@.str = private constant [4 x i8] c"abc\\00", align 1, section "\\2einit_array"\n',
        ),
        (
            "compiler-string-section-semicolon",
            '@.str = private constant [2 x i8] c";\\00", align 1, section ".init_array"\n',
        ),
        (
            "compiler-string-section-semicolon-hex",
            '@.str = private constant [2 x i8] c";\\00", align 1, section "\\2E\\69nit_array"\n',
        ),
        (
            "compiler-string-custom-section",
            '@.str = private constant [4 x i8] c"abc\\00", align 1, section ".rodata.custom"\n',
        ),
        (
            "compiler-string-escaped-backslash-section",
            '@.str = private constant [1 x i8] c"\\\\", align 1, section ".init_array"\n',
        ),
        (
            "compiler-string-comdat",
            '@.str = private constant [4 x i8] c"abc\\00", align 1, comdat\n',
        ),
        (
            "compiler-string-thread-local",
            '@.str = private thread_local constant [4 x i8] c"abc\\00"\n',
        ),
        (
            "compiler-string-externally-initialized",
            '@.str = private externally_initialized constant [4 x i8] c"abc\\00"\n',
        ),
        (
            "compiler-string-addrspace",
            '@.str = private addrspace(1) constant [4 x i8] c"abc\\00"\n',
        ),
        (
            "quoted-escaped-global-ctors",
            '@"\\6clvm.global_ctors" = appending global [0 x { i32, ptr, ptr }] []\n',
        ),
        (
            "quoted-escaped-compiler-string-name",
            '@"\\2estr" = private constant i32 1\n',
        ),
        (
            "ordinary-global-section-hex",
            '@zom.array = global i32 0, section "\\2einit_array"\n',
        ),
        (
            "ordinary-global-section-semicolon",
            '@evil = global [2 x i8] c";\\00", section ".init_array"\n',
        ),
        (
            "compiler-string-unclosed-quote",
            '@.str = private constant [4 x i8] c"abc\\00\n',
        ),
        ("evil-private-constant", "@evil = private constant i32 17\n"),
        ("external-global-external", "@evil = external global i32, align 4\n"),
    )
    for label, snippet in compiler_string_cases:
        bad_text = function_text + snippet
        if not source_ir_guard_errors("self-test", "-O0", bad_text, string_harness):
            print(
                f"formal-alive2: negative self-test failed to reject source {label}",
                file=sys.stderr,
            )
            return 1
        if validate_mutated_target(string_harness, function_text, bad_text) is None:
            print(
                f"formal-alive2: negative self-test failed to reject mutated target {label}",
                file=sys.stderr,
            )
            return 1
        print(f"negative self-test: {label}: rejected")
    if compiler_string_globals('@"\\2estr" = private constant i32 1\n'):
        print(
            "formal-alive2: negative self-test mis-exempted escaped quoted string global",
            file=sys.stderr,
        )
        return 1
    ordinary_global_section_hex = (
        f'@{symbol} = internal constant i32 17, align 4, section "\\2einit_array"\n'
    )
    if not source_ir_guard_errors(
        "self-test", "-O0", function_text + ordinary_global_section_hex, harness
    ):
        print(
            "formal-alive2: negative self-test failed to reject ordinary expected global section",
            file=sys.stderr,
        )
        return 1
    if (
        validate_mutated_target(
            harness, valid, function_text + ordinary_global_section_hex
        )
        is None
    ):
        print(
            "formal-alive2: negative self-test failed to reject mutated ordinary global section",
            file=sys.stderr,
        )
        return 1
    print("negative self-test: ordinary-global-expected-section-hex: rejected")
    expected_global_negative_cases = (
        (
            "expected-global-section-custom",
            f'@{symbol} = internal constant i32 17, align 4, section ".rodata.custom"\n',
        ),
        (
            "expected-global-section-escaped",
            f'@{symbol} = internal constant i32 17, align 4, section "\\2erodata\\2ecustom"\n',
        ),
        (
            "expected-global-comdat",
            "$c = comdat any\n"
            + f"@{symbol} = internal constant i32 17, align 4, comdat($c)\n",
        ),
        (
            "expected-global-externally-initialized",
            f"@{symbol} = internal externally_initialized constant i32 17, align 4\n",
        ),
        (
            "expected-global-addrspace",
            f"@{symbol} = internal addrspace(1) constant i32 17, align 4\n",
        ),
        (
            "expected-global-semicolon-string-section",
            f'@{symbol} = internal constant [3 x i8] c"a;\\00", align 4, section ".rodata.custom"\n',
        ),
        (
            "module-asm",
            'module asm "nop"\n',
        ),
        (
            "block-comment-spoof",
            "/*\n"
            + f"@{symbol} = internal constant i32 17, align 4\n"
            + "*/\n",
        ),
    )
    for label, snippet in expected_global_negative_cases:
        bad_text = function_text + snippet
        source_errors = source_ir_guard_errors("self-test", "-O0", bad_text, harness)
        if not source_errors:
            print(
                f"formal-alive2: negative self-test failed to reject source {label}",
                file=sys.stderr,
            )
            return 1
        target_error = validate_mutated_target(harness, valid, bad_text)
        if target_error is None:
            print(
                f"formal-alive2: negative self-test failed to reject mutated target {label}",
                file=sys.stderr,
            )
            return 1
        if label == "module-asm" and (
            not any("module asm" in error for error in source_errors)
            or "module asm" not in target_error
        ):
            print(
                "formal-alive2: negative self-test module asm rejection lacked module asm reason",
                file=sys.stderr,
            )
            return 1
        if label == "block-comment-spoof" and (
            not any("block comment" in error for error in source_errors)
            or "block comment" not in target_error
        ):
            print(
                "formal-alive2: negative self-test block comment rejection lacked block comment reason",
                file=sys.stderr,
            )
            return 1
        print(f"negative self-test: {label}: rejected")
    same_line_block_comment = valid + "/* ; */\n"
    same_line_source_errors = source_ir_guard_errors(
        "self-test", "-O0", same_line_block_comment, harness
    )
    same_line_target_error = validate_mutated_target(
        harness, valid, same_line_block_comment
    )
    if (
        not same_line_source_errors
        or not any("block comment" in error for error in same_line_source_errors)
        or same_line_target_error is None
        or "block comment" not in same_line_target_error
    ):
        print(
            "formal-alive2: negative self-test failed to reject same-line block comment",
            file=sys.stderr,
        )
        return 1
    print("negative self-test: same-line-block-comment: rejected")
    commented_valid = valid + "; /* comment */\n"
    if source_ir_guard_errors("self-test", "-O0", commented_valid, harness):
        print(
            "formal-alive2: positive self-test line comment rejected",
            file=sys.stderr,
        )
        return 1
    if validate_mutated_target(harness, valid, commented_valid) is not None:
        print(
            "formal-alive2: positive self-test mutated line comment rejected",
            file=sys.stderr,
        )
        return 1
    print("positive self-test: line comment with block markers accepted")
    undefined_string_function = (
        'target triple = "x86_64-unknown-linux-gnu"\n'
        "define i32 @zom.function.0(i32 %0) {\n"
        "entry:\n"
        "  %p = ptrtoint ptr @.str to i64\n"
        "  ret i32 %0\n"
        "}\n"
    )
    if not source_ir_guard_errors(
        "self-test", "-O0", undefined_string_function, string_harness
    ):
        print(
            "formal-alive2: negative self-test failed to reject undefined source @.str",
            file=sys.stderr,
        )
        return 1
    if validate_mutated_target(
        string_harness, function_text, undefined_string_function
    ) is None:
        print(
            "formal-alive2: negative self-test failed to reject mutated undefined @.str",
            file=sys.stderr,
        )
        return 1
    print("negative self-test: undefined-compiler-string-reference: rejected")
    quoted_function = (
        'target triple = "x86_64-unknown-linux-gnu"\n'
        "define i32 @zom.function.0(i32 %0) {\n"
        "entry:\n"
        '  %p = ptrtoint ptr @"evil.global" to i64\n'
        "  ret i32 %0\n"
        "}\n"
    )
    try:
        _, _, _, quoted_refs = parse_module_symbols(quoted_function)
    except ValueError as parse_error:
        print(
            f"formal-alive2: negative self-test failed to parse quoted global: {parse_error}",
            file=sys.stderr,
        )
        return 1
    if '"evil.global"' not in quoted_refs:
        print(
            "formal-alive2: negative self-test did not parse quoted global reference",
            file=sys.stderr,
        )
        return 1
    if not source_ir_guard_errors("self-test", "-O0", quoted_function, string_harness):
        print(
            "formal-alive2: negative self-test failed to reject source quoted global",
            file=sys.stderr,
        )
        return 1
    if validate_mutated_target(string_harness, function_text, quoted_function) is None:
        print(
            "formal-alive2: negative self-test failed to reject mutated quoted global",
            file=sys.stderr,
        )
        return 1
    print("negative self-test: quoted-global-reference: rejected")
    print(
        "negative self-test OK: undef, poison, initializer sections, source symbols, "
        "global references, compiler string globals, and global attributes fail closed"
    )
    return 0


def self_test_mutation_gate():
    """Exercise the mutation verdict gate against crafted Alive2 summaries."""

    mutation = {"expect_incorrect_min": 1}

    def report(*, incorrect, failed_to_prove, alive2_errors, example):
        verdict_text = (
            "Transformation doesn't verify!\n"
            + ("ERROR: counterexample\nExample: fake\n" if example else "")
        )
        text = (
            "define i32 @zom.function.0(i32 %0) {\n"
            "entry:\n"
            "  ret i32 %0\n"
            "}\n"
            + verdict_text
            + "----------------------------------------\n"
            "Summary:\n"
            f"  0 correct transformations\n"
            f"  {incorrect} incorrect transformations\n"
            f"  {failed_to_prove} failed-to-prove transformations\n"
            f"  {alive2_errors} Alive2 errors\n"
        )
        parsed, parse_error = parse_alive2_output(text)
        if parse_error is not None:
            print(f"formal-alive2: gate self-test parse failed: {parse_error}", file=sys.stderr)
            return None
        return mutation_kill_gate(parsed, mutation)

    cases = (
        ("killed", dict(incorrect=1, failed_to_prove=0, alive2_errors=0, example=True), "killed"),
        ("survived", dict(incorrect=0, failed_to_prove=0, alive2_errors=0, example=False), "survived"),
        (
            "failed-to-prove-with-fake-example",
            dict(incorrect=1, failed_to_prove=1, alive2_errors=0, example=True),
            "invalid",
        ),
        (
            "alive2-error",
            dict(incorrect=1, failed_to_prove=0, alive2_errors=1, example=True),
            "invalid",
        ),
        (
            "missing-example",
            dict(incorrect=1, failed_to_prove=0, alive2_errors=0, example=False),
            "invalid",
        ),
    )
    for label, kwargs, expected_status in cases:
        verdict = report(**kwargs)
        if verdict is None:
            return 1
        status, error = verdict
        if status != expected_status:
            print(
                f"formal-alive2: mutation gate self-test {label}: expected "
                f"{expected_status}, got {status} ({error})",
                file=sys.stderr,
            )
            return 1
        print(f"mutation gate self-test: {label}: {status}")
    return 0


def validate_mutated_target(harness, source_text, target_text, target_opt="-O2"):
    try:
        source_functions = parse_module_functions(source_text)
        target_functions = parse_module_functions(target_text)
        target_triple = parse_module_triple(target_text)
        declared, called, module_globals, global_refs = parse_module_symbols(target_text)
    except ValueError as error:
        return f"mutated target IR parse error: {error}"
    if not target_functions:
        return "mutated target has no define functions"
    if target_functions != source_functions:
        return "mutated target function set or signature differs from source"
    if target_triple != harness["target"]:
        return f"mutated target triple is {target_triple}, expected {harness['target']}"
    try:
        target_no_comments = "\n".join(
            strip_llvm_comment(line) for line in target_text.splitlines()
        )
        target_decoded_text = decode_llvm_quoted_strings(target_no_comments)
    except ValueError as error:
        return f"mutated target IR comment or string parse failure: {error}"
    forbidden_errors = forbidden_ir_token_errors(
        f"{harness.get('id', '<missing>')} -O2: mutated target IR",
        target_no_comments,
        target_decoded_text,
    )
    module_errors = module_construct_errors(
        f"{harness.get('id', '<missing>')} -O2: mutated target IR",
        target_no_comments,
    )
    if forbidden_errors or module_errors:
        return "; ".join(forbidden_errors + module_errors)
    allow = harness.get("tcb_allowlist", {})
    prefixes = allow.get("intrinsic_prefixes", [])
    runtime_symbols = set(allow.get("runtime_symbols", []))
    expected_globals = {
        entry["symbol"]
        for entry in harness.get("globals", {}).get(target_opt, [])
        if isinstance(entry, dict) and isinstance(entry.get("symbol"), str)
    }
    compiler_strings = set(compiler_string_globals(target_text))
    external_symbols = (
        set(declared)
        | (called - set(target_functions.keys()))
        | (set(module_globals) - compiler_strings)
        | (global_refs - set(target_functions.keys()) - compiler_strings)
    )
    for symbol in sorted(external_symbols):
        if symbol in expected_globals or symbol in runtime_symbols:
            continue
        if any(symbol.startswith(prefix) for prefix in prefixes):
            continue
        return f"mutated target external symbol @{symbol} is outside the manifest TCB allowlist"
    guard_errors = source_ir_guard_errors(
        harness.get("id", "<missing>"), target_opt, target_text, harness
    )
    if guard_errors:
        return "; ".join(guard_errors)
    return None


def write_receipt(output_dir, receipt):
    receipt_path = output_dir / "assurance-run.json"
    receipt_path.write_text(
        json.dumps(receipt, indent=2, sort_keys=True, ensure_ascii=True) + "\n",
        encoding="ascii",
    )
    return receipt_path


def run_command(args):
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
            print(f"formal-alive2: unknown option: {argument}", file=sys.stderr)
            usage()
            return 2
    if tier_name not in ("tier0", "tier1"):
        print("formal-alive2: --tier must be tier0 or tier1", file=sys.stderr)
        return 2

    manifest_rc = verify_manifest()
    if manifest_rc != 0:
        return manifest_rc
    data = load_manifest()

    tool_info = check_tools()
    if tool_info[-1] != 0:
        return tool_info[-1]
    tool, zomc_info, patch_tool, _ = tool_info
    alive_tv_bin = tool["binary"]
    zomc_bin = zomc_info["binary"]

    harnesses = data.get("alive2_harnesses", [])
    if harness_filter:
        harnesses = [item for item in harnesses if item["id"] == harness_filter]
        if not harnesses:
            print(f"formal-alive2: unknown harness: {harness_filter}", file=sys.stderr)
            return 2
    selected = [item for item in harnesses if tier_name in item.get("tiers", {})]
    if not selected:
        print(f"formal-alive2: no harnesses selected for {tier_name}", file=sys.stderr)
        return 2

    output_env = os.environ.get("ZOM_FORMAL_OUTPUT_DIR", "")
    if not output_env.strip():
        print("formal-alive2: ZOM_FORMAL_OUTPUT_DIR is not set", file=sys.stderr)
        return 2
    output_dir = Path(os.path.realpath(os.path.abspath(output_env)))
    try:
        output_dir.relative_to(REPO_ROOT)
        print("formal-alive2: ZOM_FORMAL_OUTPUT_DIR must be outside the repository", file=sys.stderr)
        return 2
    except ValueError:
        pass
    if output_dir.exists() and not output_dir.is_dir():
        print(f"formal-alive2: ZOM_FORMAL_OUTPUT_DIR is not a directory: {output_dir}", file=sys.stderr)
        return 2
    try:
        logs_dir = output_dir / "logs"
        logs_dir.mkdir(parents=True, exist_ok=True)
    except OSError as error:
        print(f"formal-alive2: cannot create ZOM_FORMAL_OUTPUT_DIR: {error}", file=sys.stderr)
        return 2

    run_start = time.time()
    started_utc = time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())
    overall_failed = False
    harness_records = []
    compile_timeout = 120

    for harness in selected:
        hid = harness["id"]
        harness_start = time.time()
        tier_spec = harness["tiers"][tier_name]
        bounds = tier_spec["bounds"]
        expected_functions = bounds["expected_functions"]
        target_opt = bounds["opt_levels"][-1]
        smt_timeout_ms = bounds["smt_timeout_ms"]
        alive2_timeout = bounds["alive2_process_timeout_seconds"]
        entries_map = {entry["function"]: entry["source"] for entry in harness["entries"]}
        harness_record = {
            "id": hid,
            "component": harness["component"],
            "source": harness["harness"],
            "status": "passed",
            "tier": tier_name,
            "duration_seconds": 0,
            "target": harness["target"],
            "opt_levels": bounds["opt_levels"],
            "smt_timeout_ms": smt_timeout_ms,
            "expected_functions": expected_functions,
            "ll": {},
            "function_sets": {},
            "summary_counts": None,
            "per_function_verdicts": [],
            "alive2_exit_code": None,
            "alive2_log": "",
            "mutations": [],
        }
        harness_failed = False
        ll_paths, ll_records, compile_error = compile_harness(
            zomc_bin, harness, tier_name, bounds, output_dir, logs_dir, compile_timeout
        )
        if compile_error is not None:
            harness_record["status"] = "failed"
            harness_record["error"] = compile_error
            harness_failed = True
            overall_failed = True
            print(f"formal-alive2: {compile_error}", file=sys.stderr)
            harness_record["duration_seconds"] = round(time.time() - harness_start, 3)
            harness_records.append(harness_record)
            continue
        harness_record["ll"] = ll_records

        module_specs = harness_modules(harness)
        modules, validation_errors = validate_modules(harness, ll_paths)
        for opt in ll_paths:
            if len(module_specs) == 1 and module_specs[0]["name"] == "":
                harness_record["function_sets"][opt] = build_function_records(
                    harness,
                    modules[opt][""]["functions"],
                    {entry["function"]: entry["source"] for entry in harness["entries"]},
                )
            else:
                harness_record["function_sets"][opt] = {}
                for spec in module_specs:
                    harness_record["function_sets"][opt][spec["name"]] = (
                        build_function_records(
                            harness,
                            modules[opt][spec["name"]]["functions"],
                            {
                                entry["function"]: entry["source"]
                                for entry in spec["entries"]
                            },
                        )
                    )
        if validation_errors:
            harness_record["status"] = "failed"
            harness_record["error"] = "; ".join(validation_errors)
            harness_failed = True
            overall_failed = True
            for message in validation_errors:
                print(f"formal-alive2: {message}", file=sys.stderr)
        else:
            total_counts = {
                "correct": 0,
                "incorrect": 0,
                "failed_to_prove": 0,
                "alive2_errors": 0,
            }
            combined_verdicts = []
            alive_logs = []
            alive_exit_codes = []
            gate_errors = []
            ran_any = False
            for spec in module_specs:
                module_name = spec["name"]
                label = module_label(hid, module_name)
                entries_map_module = {
                    entry["function"]: entry["source"] for entry in spec["entries"]
                }
                if not entries_map_module:
                    continue
                ran_any = True
                if module_name == "":
                    alive_log_name = f"{hid}-{tier_name}-alive2.log"
                else:
                    alive_log_name = f"{hid}-{module_name}-{tier_name}-alive2.log"
                alive_log_path = logs_dir / alive_log_name
                command = [
                    alive_tv_bin,
                    "--always-verify",
                    f"--smt-to={smt_timeout_ms}",
                    str(ll_paths["-O0"][module_name]),
                    str(ll_paths[target_opt][module_name]),
                ]
                try:
                    proc = subprocess.run(
                        command,
                        capture_output=True,
                        text=True,
                        timeout=alive2_timeout,
                        stdin=subprocess.DEVNULL,
                    )
                    alive_output = proc.stdout + proc.stderr
                    alive_rc = proc.returncode
                    alive_timed_out = False
                except subprocess.TimeoutExpired as error:
                    alive_output = (error.stdout or "") + (error.stderr or "")
                    alive_rc = None
                    alive_timed_out = True
                alive_log_path.write_text(alive_output, encoding="ascii", errors="replace")
                alive_logs.append(f"logs/{alive_log_name}")
                alive_exit_codes.append(alive_rc)
                if alive_timed_out:
                    gate_errors.append(f"{label}: alive-tv process timeout")
                    continue
                if alive_rc != 0:
                    gate_errors.append(f"{label}: alive-tv exit code {alive_rc}")
                    continue
                parsed, parse_error = parse_alive2_output(alive_output)
                if parse_error is not None:
                    gate_errors.append(f"{label}: {parse_error}")
                    continue
                for key in total_counts:
                    total_counts[key] += parsed["counts"][key]
                for item in sorted(parsed["functions"], key=lambda item: item["function"]):
                    verdict = {
                        "function": item["function"],
                        "verdict": item["verdict"],
                        "source": entries_map_module.get(item["function"], ""),
                    }
                    if module_name != "":
                        verdict["module"] = module_name
                    combined_verdicts.append(verdict)
                verified_names = [item["function"] for item in parsed["functions"]]
                if set(verified_names) != set(entries_map_module.keys()):
                    gate_errors.append(
                        f"{label}: verified function set does not match manifest entries"
                    )
                if len(verified_names) != len(entries_map_module):
                    gate_errors.append(
                        f"{label}: verified function count does not match manifest entries"
                    )
                if parsed["counts"]["incorrect"] != 0:
                    gate_errors.append(f"{label}: incorrect transformations reported")
                if parsed["counts"]["failed_to_prove"] != 0:
                    gate_errors.append(f"{label}: failed-to-prove transformations reported")
                if parsed["counts"]["alive2_errors"] != 0:
                    gate_errors.append(f"{label}: Alive2 errors reported")
                if parsed["counts"]["correct"] != len(verified_names):
                    gate_errors.append(
                        f"{label}: Summary correct count does not equal verified function count"
                    )
                if any(item["verdict"] != "correct" for item in parsed["functions"]):
                    gate_errors.append(f"{label}: per-function verdict is not correct")
            harness_record["summary_counts"] = total_counts if ran_any else None
            harness_record["per_function_verdicts"] = combined_verdicts
            if len(alive_logs) == 1:
                harness_record["alive2_log"] = alive_logs[0]
            else:
                harness_record["alive2_log"] = ",".join(alive_logs)
            harness_record["alive2_logs"] = alive_logs
            if len(alive_exit_codes) == 1:
                harness_record["alive2_exit_code"] = alive_exit_codes[0]
            else:
                harness_record["alive2_exit_code"] = alive_exit_codes[0] if alive_exit_codes else None
            harness_record["alive2_exit_codes"] = alive_exit_codes
            if total_counts["correct"] < expected_functions or expected_functions <= 0:
                gate_errors.append("correct count is below expected function count")
            if gate_errors:
                harness_record["status"] = "failed"
                harness_record["error"] = "; ".join(gate_errors)
                harness_failed = True
                overall_failed = True
                for message in gate_errors:
                    print(f"formal-alive2: {hid} {tier_name}: {message}", file=sys.stderr)
            else:
                print(
                    f"formal-alive2: {hid} {tier_name}: passed "
                    f"(correct={total_counts['correct']}, "
                    f"incorrect={total_counts['incorrect']}, "
                    f"failed-to-prove={total_counts['failed_to_prove']}, "
                    f"alive2-errors={total_counts['alive2_errors']}, "
                    f"smt-to={smt_timeout_ms})"
                )

        if mutation_requested:
            for mutation in harness.get("mutations", []):
                patch_name = mutation["patch"]
                patch_path = MUTATION_DIR / patch_name
                mutation_start = time.time()
                mutation_record = {
                    "patch": patch_name,
                    "patch_sha256": sha256_bytes(patch_path.read_bytes()),
                    "fault_class": mutation["fault_class"],
                    "side": mutation["side"],
                    "opt_level": mutation["opt_level"],
                    "summary": mutation["summary"],
                    "status": "error",
                    "duration_seconds": 0,
                    "patch_exit_code": None,
                    "alive2_exit_code": None,
                    "summary_counts": None,
                    "per_function_verdicts": [],
                    "counterexample_logged": False,
                    "log": "",
                }
                mutation_work = (
                    output_dir
                    / "work"
                    / hid
                    / "mutations"
                    / parse_patch_stem(patch_name)
                )
                mutation_work.mkdir(parents=True, exist_ok=True)
                mutated_target = mutation_work / "target.ll"
                primary_module = module_specs[0]
                primary_key = primary_module["name"]
                mutation_opt = mutation["opt_level"]
                shutil.copyfile(ll_paths[mutation_opt][primary_key], mutated_target)
                try:
                    patch_proc = subprocess.run(
                        [patch_tool, "--batch", "--forward", "--fuzz=0", "-p1"],
                        cwd=str(mutation_work),
                        input=patch_path.read_bytes(),
                        capture_output=True,
                        timeout=30,
                    )
                    patch_rc = patch_proc.returncode
                    patch_output = (patch_proc.stdout + patch_proc.stderr).decode(
                        "ascii", errors="replace"
                    )
                except (OSError, subprocess.TimeoutExpired) as error:
                    patch_rc = -1
                    patch_output = f"patch invocation failed: {error}"
                mutation_record["patch_exit_code"] = patch_rc
                patch_log_name = f"{hid}-mutation-{parse_patch_stem(patch_name)}-{tier_name}-patch.log"
                (logs_dir / patch_log_name).write_text(patch_output, encoding="ascii", errors="replace")
                if patch_rc != 0:
                    mutation_record["error"] = "patch failed to apply cleanly"
                    harness_failed = True
                    overall_failed = True
                    print(
                        f"formal-alive2: {hid} mutation {patch_name} {tier_name}: patch failed to apply",
                        file=sys.stderr,
                    )
                    mutation_record["duration_seconds"] = round(time.time() - mutation_start, 3)
                    harness_record["mutations"].append(mutation_record)
                    continue
                try:
                    source_text = ll_paths["-O0"][primary_key].read_text(
                        encoding="ascii", errors="strict"
                    )
                    target_text = mutated_target.read_text(encoding="ascii", errors="strict")
                except UnicodeDecodeError as error:
                    mutation_record["error"] = f"mutated target IR is not ASCII: {error}"
                    harness_failed = True
                    overall_failed = True
                    print(
                        f"formal-alive2: {hid} mutation {patch_name} {tier_name}: "
                        f"mutated target IR is not ASCII",
                        file=sys.stderr,
                    )
                    mutation_record["duration_seconds"] = round(time.time() - mutation_start, 3)
                    harness_record["mutations"].append(mutation_record)
                    continue
                mutation_harness = dict(harness)
                mutation_harness["globals"] = primary_module["globals"]
                mutated_error = validate_mutated_target(
                    mutation_harness, source_text, target_text, mutation_opt
                )
                if mutated_error is not None:
                    mutation_record["error"] = mutated_error
                    harness_failed = True
                    overall_failed = True
                    print(
                        f"formal-alive2: {hid} mutation {patch_name} {tier_name}: {mutated_error}",
                        file=sys.stderr,
                    )
                    mutation_record["duration_seconds"] = round(time.time() - mutation_start, 3)
                    harness_record["mutations"].append(mutation_record)
                    continue
                mutation_log_name = (
                    f"{hid}-mutation-{parse_patch_stem(patch_name)}-{tier_name}-alive2.log"
                )
                mutation_log_path = logs_dir / mutation_log_name
                command = [
                    alive_tv_bin,
                    "--always-verify",
                    f"--smt-to={smt_timeout_ms}",
                    str(ll_paths["-O0"][primary_key]),
                    str(mutated_target),
                ]
                try:
                    proc = subprocess.run(
                        command,
                        capture_output=True,
                        text=True,
                        timeout=alive2_timeout,
                        stdin=subprocess.DEVNULL,
                    )
                    output = proc.stdout + proc.stderr
                    rc = proc.returncode
                    timed_out = False
                except subprocess.TimeoutExpired as error:
                    output = (error.stdout or "") + (error.stderr or "")
                    rc = None
                    timed_out = True
                mutation_log_path.write_text(output, encoding="ascii", errors="replace")
                mutation_record["log"] = f"logs/{mutation_log_name}"
                mutation_record["alive2_exit_code"] = rc
                if timed_out:
                    mutation_record["error"] = "alive-tv process timeout"
                    harness_failed = True
                    overall_failed = True
                    print(
                        f"formal-alive2: {hid} mutation {patch_name} {tier_name}: timeout",
                        file=sys.stderr,
                    )
                elif rc != 0:
                    mutation_record["error"] = f"alive-tv parse or harness error: exit {rc}"
                    harness_failed = True
                    overall_failed = True
                    print(
                        f"formal-alive2: {hid} mutation {patch_name} {tier_name}: "
                        f"alive-tv exit {rc} is an invalid mutation harness",
                        file=sys.stderr,
                    )
                else:
                    parsed, parse_error = parse_alive2_output(output)
                    if parse_error is not None:
                        mutation_record["error"] = f"alive2 summary parse error: {parse_error}"
                        harness_failed = True
                        overall_failed = True
                        print(
                            f"formal-alive2: {hid} mutation {patch_name} {tier_name}: {parse_error}",
                            file=sys.stderr,
                        )
                    else:
                        mutation_record["summary_counts"] = parsed["counts"]
                        mutation_record["per_function_verdicts"] = [
                            {
                                "function": item["function"],
                                "verdict": item["verdict"],
                            }
                            for item in sorted(parsed["functions"], key=lambda item: item["function"])
                        ]
                        mutation_record["counterexample_logged"] = parsed["counterexample_logged"]
                        verdict, gate_error = mutation_kill_gate(parsed, mutation)
                        if verdict == "invalid":
                            mutation_record["error"] = gate_error
                            harness_failed = True
                            overall_failed = True
                            print(
                                f"formal-alive2: {hid} mutation {patch_name} {tier_name}: "
                                f"{gate_error}",
                                file=sys.stderr,
                            )
                        elif verdict == "survived":
                            mutation_record["status"] = "survived"
                            mutation_record["error"] = gate_error
                            harness_failed = True
                            overall_failed = True
                            print(
                                f"formal-alive2: {hid} mutation {patch_name} {tier_name}: survived "
                                f"({gate_error})",
                                file=sys.stderr,
                            )
                        else:
                            mutation_record["status"] = "killed"
                            print(
                                f"formal-alive2: {hid} mutation {patch_name} {tier_name}: killed "
                                f"(incorrect={parsed['counts']['incorrect']}, "
                                f"failed-to-prove={parsed['counts']['failed_to_prove']}, "
                                f"alive2-errors={parsed['counts']['alive2_errors']})"
                            )
                mutation_record["duration_seconds"] = round(time.time() - mutation_start, 3)
                harness_record["mutations"].append(mutation_record)

        if harness_failed:
            harness_record["status"] = "failed"
        harness_record["duration_seconds"] = round(time.time() - harness_start, 3)
        harness_records.append(harness_record)

    duration_seconds = round(time.time() - run_start, 3)
    final_status = "failed" if overall_failed else "passed"
    manifest_sha = sha256_bytes(MANIFEST.read_bytes())
    try:
        head = subprocess.run(
            ["git", "-c", "safe.directory=*", "-C", str(REPO_ROOT), "rev-parse", "HEAD"],
            capture_output=True,
            text=True,
            stdin=subprocess.DEVNULL,
        ).stdout.strip()
    except OSError:
        head = "unknown"
    try:
        status_output = subprocess.run(
            ["git", "-c", "safe.directory=*", "-C", str(REPO_ROOT), "status", "--porcelain"],
            capture_output=True,
            text=True,
            stdin=subprocess.DEVNULL,
        ).stdout
    except OSError:
        status_output = ""
    receipt = {
        "contract": "zom-assurance-run",
        "status": final_status,
        "tier": tier_name,
        "mutation_requested": mutation_requested,
        "started_utc": started_utc,
        "duration_seconds": duration_seconds,
        "manifest_sha256": manifest_sha,
        "rfc0067_level4_binding": "OPEN",
        "tool": {
            "name": tool["name"],
            "release": tool["release"],
            "release_line": tool["release_line"],
            "binary": tool["binary"],
            "binary_sha256": tool["binary_sha256"],
            "version_output": tool["version_output"],
        },
        "zomc": zomc_info,
        "z3": {
            "version": tool["z3_version"],
            "library": tool["z3_library"],
        },
        "llvm": {
            "version": tool["llvm_version"],
        },
        "repository": {
            "head": head,
            "dirty": bool(status_output.strip()),
        },
        "harnesses": harness_records,
    }
    receipt_path = write_receipt(output_dir, receipt)
    print(f"receipt: {receipt_path}")
    if overall_failed:
        print("formal-alive2: run FAILED", file=sys.stderr)
        return 1
    print("formal-alive2: run passed")
    return 0


def main():
    if not ARGS:
        usage()
        return 2
    command = ARGS[0]
    rest = ARGS[1:]
    if command == "list":
        return list_harnesses()
    if command == "verify-manifest":
        return verify_manifest()
    if command == "self-test":
        if self_test_ir_guards() != 0:
            return 1
        return self_test_mutation_gate()
    if command == "run":
        return run_command(rest)
    print(f"formal-alive2: unknown subcommand: {command}", file=sys.stderr)
    usage()
    return 2


sys.exit(main())
PY
