#!/usr/bin/env bash
# Weak-memory GenMC proof bundle runner for RFC 0071 Track A Layer 2 Stage 1b.
#
# Subcommands:
#   list
#   verify-manifest
#   run --tier tier0|tier1 [--harness NAME] [--mutation]
#
# Exit codes: 0 success, 1 verification or contract failure, 2 usage or
# missing or unsupported tool configuration. Every failure is closed: no
# harness, model, or mutation may be silently skipped.

set -u
set -o pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../../.." && pwd)"

if ! command -v python3 >/dev/null 2>&1; then
  echo "formal-genmc: python3 is required" >&2
  exit 2
fi

exec python3 - "$SCRIPT_DIR" "$REPO_ROOT" "$@" <<'PY'
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

SCRIPT_DIR = Path(sys.argv[1]).resolve()
REPO_ROOT = Path(sys.argv[2]).resolve()
ARGS = sys.argv[3:]

MANIFEST = REPO_ROOT / "tests" / "formal" / "assurance-manifest.json"
HARNESS_DIR = SCRIPT_DIR / "harnesses"
STUB_DIR = SCRIPT_DIR / "stubs"
STUB_INCLUDE_DIR = STUB_DIR / "include"
MUTATION_DIR = SCRIPT_DIR / "mutations"

EXPECTED_GENMC_VERSION = "GenMC v0.20.0"
EXPECTED_TARBALL_FILENAME = "genmc-v0.20.0.tar.gz"
EXPECTED_TARBALL_SHA256 = "8abdb9d0a758a16197fbdd7dca233c058edd18940734ce8398bcd6ec671963ae"
EXPECTED_DOCKER_DIGEST = (
    "sha256:a01682f5a7ec385efc4415f536b0afcafc47523a987af036dae62169c04fa709"
)
EXPECTED_DOCKER_TAG = "v0.20.0"

KNOWN_WARNINGS = {
    "WARNING: In-place revisiting and symmetry reduction have no effect under dependency-tracking models",
    "WARNING: Atomic xchg support is experimental under dependency-tracking models!",
    "WARNING: Cannot get variable naming info!\n"
    "Please submit a bug report to michalis.kokologiannakis@inf.ethz.ch",
}
INLINE_ASM_WARNING = "Arbitrary inline assembly not supported"

ALLOWED_EXTRA_GENMC_FLAGS = (
    "--disable-spin-assume",
    "--unroll=",
    "--no-unroll=",
)

ALLOWED_CLANG_FLAGS = {"-U__linux__"}

ERROR_TYPES = (
    "Safety violation",
    "Recovery error",
    "Liveness violation",
    "Non-atomic race",
    "Unordered writes",
    "Unfreed memory",
    "Malloc-free race",
    "Attempt to free non-allocated memory",
    "Double-free error",
    "Allocation error",
    "Attempt to read from uninitialized memory",
    "Attempt to access non-allocated memory",
    "Attempt to access freed memory",
    "Invalid create() operation",
    "Invalid join() operation",
    "Invalid unlock() operation",
    "Invalid barrier_init() operation",
    "Execution not barrier-well-formed",
    "Annotation error",
    "Mixed-size accesses",
    "Linearizability error",
)
ERROR_RE = re.compile(r"^Error: (" + "|".join(re.escape(t) for t in ERROR_TYPES) + r")!?\s*$", re.M)


def usage():
    print(
        "usage: run.sh list | verify-manifest | run --tier tier0|tier1 [--harness NAME] [--mutation]",
        file=sys.stderr,
    )


def load_manifest_raw():
    raw = MANIFEST.read_bytes()
    return raw, raw.decode("ascii")


def verify_manifest():
    if not MANIFEST.is_file():
        print(f"formal-genmc: manifest missing: {MANIFEST}", file=sys.stderr)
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

    canonical = json.dumps(data, indent=2, sort_keys=True, ensure_ascii=True) + "\n"
    if canonical != text:
        fail("manifest is not canonical deterministic JSON (sorted keys, two-space indent, ASCII)")
    if data.get("contract") != "zom-assurance-manifest":
        fail("unexpected contract identifier")

    tools = data.get("tools", {})
    genmc = tools.get("genmc", {})
    if not isinstance(genmc, dict):
        fail("tools.genmc is missing")
        genmc = {}
    if genmc.get("name") != "genmc":
        fail("tools.genmc name is not genmc")
    if genmc.get("release") != EXPECTED_DOCKER_TAG:
        fail("tools.genmc release is not pinned to v0.20.0")
    artifacts = genmc.get("artifacts", [])
    if not isinstance(artifacts, list) or len(artifacts) != 1:
        fail("tools.genmc must declare exactly one source artifact")
    else:
        artifact = artifacts[0]
        if artifact.get("filename") != EXPECTED_TARBALL_FILENAME:
            fail("tools.genmc tarball filename does not match the pinned archive")
        if artifact.get("platform") != "source":
            fail("tools.genmc artifact platform must be source")
        if artifact.get("sha256") != EXPECTED_TARBALL_SHA256:
            fail("tools.genmc tarball sha256 does not match the pinned digest")
    docker = genmc.get("docker", {})
    if not isinstance(docker, dict):
        fail("tools.genmc docker identity is missing")
    else:
        if docker.get("tag") != EXPECTED_DOCKER_TAG:
            fail("tools.genmc docker tag is not pinned to v0.20.0")
        if docker.get("digest") != EXPECTED_DOCKER_DIGEST:
            fail("tools.genmc docker digest does not match the pinned digest")
        repository = docker.get("repository")
        if not (isinstance(repository, list) and repository == ["genmc", "genmc"]):
            fail("tools.genmc docker repository parts must be genmc and genmc")

    deferred = data.get("deferred_components", [])
    deferred_json = json.dumps(deferred)
    for token in ("RFC 0063", "RFC 0064", "Stage 3", "Stage 5"):
        if token not in deferred_json:
            fail(f"deferred_components missing {token}")
    if "Stage 1b and Stage 2 GenMC weak-memory harness" in deferred_json:
        fail("deferred_components still lists the broad Stage 1b GenMC deferral")
    for component in deferred:
        name = component.get("component", "")
        reason = component.get("reason", "")
        if "GenMC" in name or "Stage 1b" in name or component.get("stage") == "Stage 1b and Stage 2":
            fail(f"deferred_components must not list a broad Stage 1b deferral: {name}")
        if name in ("rfc-0063-primitives", "rfc-0064-primitives"):
            if "Stage 2 GenMC" not in reason:
                fail(f"{name}: deferred reason must note Stage 2 GenMC remains deferred")
    if "freestanding-allocator" in deferred_json or "freestanding-alloc.c" in deferred_json:
        fail("deferred_components must not list the freestanding allocator after Stage 1a-1")
    for token in ("task-*", "task-linux.c", "task-darwin.c", "task.h", "trampoline-linux.S"):
        if token in deferred_json:
            fail(f"deferred_components must not list the task runtime after Stage 1a-2: {token}")

    harnesses = data.get("genmc_harnesses", [])
    if not isinstance(harnesses, list) or not harnesses:
        fail("genmc_harnesses is missing or empty")
        harnesses = []

    harness_files = sorted(path.name[:-2] for path in HARNESS_DIR.glob("*.c"))
    manifest_ids = [item.get("id") for item in harnesses]
    if sorted(manifest_ids) != harness_files:
        fail("genmc_harnesses ids do not match harness source files")
    if len(set(manifest_ids)) != len(manifest_ids):
        fail("genmc_harnesses contains duplicate ids")

    referenced_patches = set()
    referenced_stubs = set()
    referenced_headers = set()
    for harness in harnesses:
        hid = harness.get("id", "<missing>")
        for field in ("component", "layer", "harness"):
            if not isinstance(harness.get(field), str) or not harness.get(field):
                fail(f"{hid}: missing {field}")
        if harness.get("layer") != "Layer 2":
            fail(f"{hid}: layer must be Layer 2")
        if harness.get("harness") != f"{hid}.c":
            fail(f"{hid}: harness filename must match id")
        if harness.get("models") != ["rc11", "imm"]:
            fail(f"{hid}: models must be rc11 and imm")
        sources = harness.get("sources", [])
        if not isinstance(sources, list) or not sources:
            fail(f"{hid}: missing sources")
        else:
            runtime_files = {path.name for path in (REPO_ROOT / "runtime").rglob("*") if path.is_file()}
            for source in sources:
                if source not in runtime_files:
                    fail(f"{hid}: source file not found under runtime: {source}")
        stubs = harness.get("stubs", [])
        for stub in stubs:
            referenced_stubs.add(stub)
            if not (STUB_DIR / stub).is_file():
                fail(f"{hid}: stub file missing: {stub}")
        headers = harness.get("stub_headers", [])
        for header in headers:
            referenced_headers.add(header)
            if not (STUB_INCLUDE_DIR / header).is_file():
                fail(f"{hid}: stub header missing: {header}")
        clang_flags = harness.get("clang_flags", [])
        for flag in clang_flags:
            if flag not in ALLOWED_CLANG_FLAGS:
                fail(f"{hid}: unsupported clang flag: {flag}")
        properties = harness.get("properties", [])
        if not isinstance(properties, list) or not properties:
            fail(f"{hid}: missing properties")
        tcb = harness.get("tcb", [])
        if not isinstance(tcb, list) or not tcb:
            fail(f"{hid}: missing tcb")
        tiers = harness.get("tiers", {})
        if not isinstance(tiers, dict) or set(tiers.keys()) != {"tier0", "tier1"}:
            fail(f"{hid}: tiers must declare tier0 and tier1")
            tiers = {}
        for tier_name in ("tier0", "tier1"):
            tier = tiers.get(tier_name)
            if not isinstance(tier, dict):
                continue
            if not isinstance(tier.get("bounds"), dict) or not tier.get("bounds"):
                fail(f"{hid}: {tier_name} missing bounds")
            defines = tier.get("defines", [])
            if not isinstance(defines, list):
                fail(f"{hid}: {tier_name} defines must be a list")
            else:
                for define in defines:
                    if not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*=[A-Za-z0-9_]+", str(define)):
                        fail(f"{hid}: {tier_name} invalid define: {define}")
            genmc_flags = tier.get("genmc_flags", [])
            if not isinstance(genmc_flags, list):
                fail(f"{hid}: {tier_name} genmc_flags must be a list")
            else:
                for flag in genmc_flags:
                    if not any(str(flag) == allowed or str(flag).startswith(allowed)
                               for allowed in ALLOWED_EXTRA_GENMC_FLAGS):
                        fail(f"{hid}: {tier_name} unsupported genmc flag: {flag}")
            for field in ("expected_complete", "expected_blocked", "allowed_warnings"):
                value = tier.get(field, {})
                if not isinstance(value, dict) or set(value.keys()) != {"rc11", "imm"}:
                    fail(f"{hid}: {tier_name} {field} must declare rc11 and imm")
            complete = tier.get("expected_complete", {})
            blocked = tier.get("expected_blocked", {})
            for model in ("rc11", "imm"):
                value = complete.get(model)
                if not isinstance(value, int) or isinstance(value, bool) or value <= 0:
                    fail(f"{hid}: {tier_name} expected_complete {model} must be a positive integer")
                value = blocked.get(model)
                if not isinstance(value, int) or isinstance(value, bool) or value < 0:
                    fail(f"{hid}: {tier_name} expected_blocked {model} must be a non-negative integer")
                warnings = tier.get("allowed_warnings", {}).get(model, [])
                if not isinstance(warnings, list):
                    fail(f"{hid}: {tier_name} allowed_warnings {model} must be a list")
                else:
                    for warning in warnings:
                        if warning not in KNOWN_WARNINGS:
                            fail(f"{hid}: {tier_name} non-allowlisted warning: {warning!r}")
                        if INLINE_ASM_WARNING in str(warning):
                            fail(f"{hid}: {tier_name} must not allow inline assembly warnings")
        mutations = harness.get("mutations", [])
        if not isinstance(mutations, list) or not mutations:
            fail(f"{hid}: mutations missing")
        else:
            for mutation in mutations:
                patch = mutation.get("patch")
                if not patch or not (MUTATION_DIR / patch).is_file():
                    fail(f"{hid}: mutation patch missing: {patch}")
                else:
                    if patch in referenced_patches:
                        fail(f"{hid}: duplicate mutation patch reference: {patch}")
                    referenced_patches.add(patch)
                if not isinstance(mutation.get("summary"), str) or not mutation.get("summary"):
                    fail(f"{hid}: mutation {patch} missing summary")
                if mutation.get("expect_exit") != 42:
                    fail(f"{hid}: mutation {patch} expect_exit must be 42")

    actual_patches = sorted(path.name for path in MUTATION_DIR.glob("*.patch"))
    if sorted(referenced_patches) != actual_patches:
        fail("manifest mutation patches do not match mutation patch files")
    actual_stubs = sorted(path.name for path in STUB_DIR.glob("*.c"))
    if sorted(referenced_stubs) != actual_stubs:
        fail("manifest stubs do not match stub source files")
    actual_headers = sorted(path.name for path in STUB_INCLUDE_DIR.glob("*.h"))
    if sorted(referenced_headers) != actual_headers:
        fail("manifest stub_headers do not match stub include headers")

    for path in list(HARNESS_DIR.rglob("*")) + list(STUB_DIR.rglob("*")):
        if path.is_file() and path.suffix in (".c", ".h"):
            content = path.read_text(encoding="utf-8", errors="replace")
            if re.search(r"#\s*include\s*[<\"]stdatomic\.h[>\"]", content):
                fail(f"GenMC proof bundle must not include stdatomic.h: {path.name}")

    if not errors:
        for patch_name in actual_patches:
            patch_path = MUTATION_DIR / patch_name
            git_check = subprocess.run(
                ["git", "-c", "safe.directory=*", "-C", str(REPO_ROOT), "apply", "--check", str(patch_path)],
                capture_output=True,
                text=True,
                stdin=subprocess.DEVNULL,
            )
            if git_check.returncode != 0:
                fail(f"mutation patch fails git apply --check: {patch_name}: {git_check.stderr.strip()}")
            patch_tool = shutil.which("patch")
            if patch_tool is not None:
                patch_bytes = patch_path.read_bytes()
                patch_check = subprocess.run(
                    [patch_tool, "--dry-run", "--batch", "--forward", "-p1", "-d", str(REPO_ROOT)],
                    input=patch_bytes,
                    capture_output=True,
                )
                if patch_check.returncode != 0:
                    fail(f"mutation patch fails patch --dry-run: {patch_name}")

    if errors:
        for error in errors:
            print(f"manifest contract FAIL: {error}", file=sys.stderr)
        return 1
    print("manifest contract OK")
    return 0


def load_manifest():
    _, text = load_manifest_raw()
    return json.loads(text)


def list_harnesses():
    try:
        data = load_manifest()
    except Exception as error:
        print(f"formal-genmc: cannot read manifest: {error}", file=sys.stderr)
        return 2
    for harness in data.get("genmc_harnesses", []):
        tiers = ",".join(sorted(harness.get("tiers", {}).keys()))
        patches = ",".join(item.get("patch", "") for item in harness.get("mutations", []))
        print(
            f"{harness['id']}\ttiers={tiers}\t"
            f"models={','.join(harness.get('models', []))}\tmutations={patches}"
        )
    return 0


def check_genmc_tool():
    genmc_bin = os.environ.get("GENMC_BIN", "")
    if not genmc_bin:
        print("formal-genmc: GENMC_BIN is not set", file=sys.stderr)
        return None, None, 2
    binary = Path(genmc_bin)
    if not binary.is_file():
        print(f"formal-genmc: GENMC_BIN does not exist: {genmc_bin}", file=sys.stderr)
        return None, None, 2
    if not os.access(binary, os.X_OK):
        print(f"formal-genmc: GENMC_BIN is not executable: {genmc_bin}", file=sys.stderr)
        return None, None, 2
    try:
        version_proc = subprocess.run(
            [str(binary), "--version"],
            capture_output=True,
            text=True,
            timeout=30,
            stdin=subprocess.DEVNULL,
        )
    except (OSError, subprocess.TimeoutExpired) as error:
        print(f"formal-genmc: GENMC_BIN --version failed: {error}", file=sys.stderr)
        return None, None, 2
    version_output = version_proc.stdout + version_proc.stderr
    if version_proc.returncode != 0:
        print(f"formal-genmc: GENMC_BIN --version exited {version_proc.returncode}", file=sys.stderr)
        return None, None, 2
    version_line = ""
    for line in version_output.splitlines():
        if "GenMC v0.20.0" in line:
            version_line = line.strip()
            break
    if not re.search(
        r"(?<![0-9.])" + re.escape(EXPECTED_GENMC_VERSION) + r"(?![0-9.])",
        version_output,
    ):
        print(
            f"formal-genmc: GENMC_BIN is not pinned {EXPECTED_GENMC_VERSION}: "
            f"{version_output.strip()}",
            file=sys.stderr,
        )
        return None, None, 2
    try:
        help_proc = subprocess.run(
            [str(binary), "--help"],
            capture_output=True,
            text=True,
            timeout=30,
            stdin=subprocess.DEVNULL,
        )
    except (OSError, subprocess.TimeoutExpired) as error:
        print(f"formal-genmc: GENMC_BIN --help failed: {error}", file=sys.stderr)
        return None, None, 2
    help_output = help_proc.stdout + help_proc.stderr
    if help_proc.returncode != 0:
        print(f"formal-genmc: GENMC_BIN --help exited {help_proc.returncode}", file=sys.stderr)
        return None, None, 2
    for required in (
        "--rc11",
        "--imm",
        "--disable-mm-detector",
        "--disable-estimation",
        "--mode",
    ):
        if required not in help_output:
            print(
                f"formal-genmc: GENMC_BIN does not support required option: {required}",
                file=sys.stderr,
            )
            return None, None, 2
    return str(binary), version_line or EXPECTED_GENMC_VERSION, 0


def sha256_bytes(data):
    return hashlib.sha256(data).hexdigest()


def check_warnings(text, allowed_warnings):
    if INLINE_ASM_WARNING in text:
        return f"rejected inline assembly warning: {INLINE_ASM_WARNING}"
    compiler_warning = re.search(
        r"(?m)^[^\n]*?:\d+:\d+: warning:|^[0-9]+ warning(?:\(s\))? generated\.", text
    )
    if compiler_warning:
        return f"rejected compiler warning: {compiler_warning.group(0).strip()}"
    positions = [match.start() for match in re.finditer(r"(?m)^WARNING: ", text)]
    for position in positions:
        if any(text.startswith(warning, position) for warning in allowed_warnings):
            continue
        snippet = text[position : position + 160].splitlines()[0]
        return f"non-allowlisted warning: {snippet}"
    return None


def parse_verification_output(text, allowed_warnings):
    warning_error = check_warnings(text, allowed_warnings)
    if warning_error:
        return None, warning_error
    lines = [line.strip() for line in text.splitlines()]
    if "*** Verification complete." not in lines:
        return None, "missing verification completion marker"
    if "No errors were detected." not in lines:
        return None, "missing no-errors marker"
    if any("Verification unsuccesful" in line for line in lines):
        return None, "unexpected verification failure"
    if any("Estimation complete" in line for line in lines):
        return None, "estimation mode is not allowed"
    complete_matches = re.findall(r"^Number of complete executions explored: (\d+)\s*$", text, re.M)
    if len(complete_matches) != 1:
        return None, "missing or ambiguous complete execution count"
    complete = int(complete_matches[0])
    blocked_matches = re.findall(r"^Number of blocked executions seen: (\d+)\s*$", text, re.M)
    if len(blocked_matches) > 1:
        return None, "ambiguous blocked execution count"
    blocked = int(blocked_matches[0]) if blocked_matches else 0
    if complete <= 0:
        return None, "complete execution count must be positive"
    if re.search(r"exceeded bound", text):
        return None, "execution bound was exceeded"
    encountered = sorted(
        warning.strip() for warning in KNOWN_WARNINGS if warning in text
    )
    return {"complete": complete, "blocked": blocked, "warnings": encountered}, None


def parse_mutation_output(text, allowed_warnings):
    warning_error = check_warnings(text, allowed_warnings)
    if warning_error:
        return None, warning_error
    lines = [line.strip() for line in text.splitlines()]
    if "*** Verification unsuccesful." not in lines:
        return None, "missing mutation failure marker"
    error_match = ERROR_RE.search(text)
    if error_match is None:
        return None, "missing recognized verification error type"
    if "Event (" not in text or "in graph:" not in text:
        return None, "missing error graph"
    return {"error": error_match.group(1)}, None


def build_command(
    genmc_bin,
    model,
    tier,
    harness,
    harness_clang_flags,
    source_root,
    harness_file,
    stub_include_dir,
):
    command = [
        genmc_bin,
        f"--{model}",
        "--disable-mm-detector",
        "--disable-estimation",
    ]
    command.extend(tier.get("genmc_flags", []))
    command.append("--")
    command.extend(harness_clang_flags)
    for define in tier.get("defines", []):
        command.append(f"-D{define}")
    command.extend(["-I", str(source_root)])
    if harness.get("stub_headers"):
        command.extend(["-I", str(stub_include_dir)])
    command.append(str(harness_file))
    return command


def run_genmc(command, timeout_seconds):
    try:
        proc = subprocess.run(
            command,
            capture_output=True,
            text=True,
            timeout=timeout_seconds,
            stdin=subprocess.DEVNULL,
        )
        return proc.returncode, proc.stdout + proc.stderr, False
    except subprocess.TimeoutExpired as error:
        output = ""
        if error.stdout:
            output += error.stdout if isinstance(error.stdout, str) else error.stdout.decode("utf-8", "replace")
        if error.stderr:
            output += error.stderr if isinstance(error.stderr, str) else error.stderr.decode("utf-8", "replace")
        return None, output, True
    except OSError as error:
        return None, f"formal-genmc: failed to execute GENMC_BIN: {error}", False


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
            print(f"formal-genmc: unknown option: {argument}", file=sys.stderr)
            usage()
            return 2
    if tier_name not in ("tier0", "tier1"):
        print("formal-genmc: --tier must be tier0 or tier1", file=sys.stderr)
        return 2

    manifest_rc = verify_manifest()
    if manifest_rc != 0:
        return manifest_rc
    data = load_manifest()
    genmc_bin, version_line, tool_rc = check_genmc_tool()
    if tool_rc != 0:
        return tool_rc

    harnesses = data.get("genmc_harnesses", [])
    if harness_filter:
        harnesses = [item for item in harnesses if item["id"] == harness_filter]
        if not harnesses:
            print(f"formal-genmc: unknown harness: {harness_filter}", file=sys.stderr)
            return 2
    selected = [item for item in harnesses if tier_name in item.get("tiers", {})]
    if not selected:
        print(f"formal-genmc: no harnesses selected for {tier_name}", file=sys.stderr)
        return 2

    output_dir = Path(os.environ.get("ZOM_FORMAL_OUTPUT_DIR") or (REPO_ROOT.parent / "zom-formal-output-genmc"))
    output_real = Path(os.path.realpath(os.path.abspath(str(output_dir))))
    try:
        output_real.relative_to(REPO_ROOT)
        print("formal-genmc: ZOM_FORMAL_OUTPUT_DIR must be outside the repository", file=sys.stderr)
        return 2
    except ValueError:
        pass
    output_dir = output_real
    logs_dir = output_dir / "logs"
    logs_dir.mkdir(parents=True, exist_ok=True)

    timeout_seconds = 240
    timeout_env = os.environ.get("GENMC_TIMEOUT_SECONDS")
    if timeout_env:
        try:
            timeout_seconds = int(timeout_env)
        except ValueError:
            print("formal-genmc: GENMC_TIMEOUT_SECONDS must be an integer", file=sys.stderr)
            return 2
        if timeout_seconds <= 0:
            print("formal-genmc: GENMC_TIMEOUT_SECONDS must be positive", file=sys.stderr)
            return 2

    run_start = time.time()
    started_utc = time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())
    overall_failed = False
    harness_records = []

    for harness in selected:
        hid = harness["id"]
        harness_start = time.time()
        tier = harness["tiers"][tier_name]
        harness_record = {
            "id": hid,
            "status": "passed",
            "duration_seconds": 0,
            "models": {},
            "mutations": [],
        }
        harness_failed = False
        harness_file = HARNESS_DIR / harness["harness"]

        for model in ("rc11", "imm"):
            expected_complete = tier["expected_complete"][model]
            expected_blocked = tier["expected_blocked"][model]
            allowed_warnings = tier["allowed_warnings"][model]
            command = build_command(
                genmc_bin,
                model,
                tier,
                harness,
                harness.get("clang_flags", []),
                REPO_ROOT,
                harness_file,
                STUB_INCLUDE_DIR,
            )
            log_name = f"{hid}-{tier_name}-{model}.log"
            log_path = logs_dir / log_name
            rc, output, timed_out = run_genmc(command, timeout_seconds)
            log_path.write_text(output, encoding="utf-8")
            model_record = {
                "status": "passed",
                "exit_code": rc,
                "expected_complete": expected_complete,
                "expected_blocked": expected_blocked,
                "complete": None,
                "blocked": None,
                "warnings": [],
                "log": f"logs/{log_name}",
            }
            if timed_out:
                model_record["status"] = "failed"
                model_record["error"] = "timeout"
                harness_failed = True
                print(f"formal-genmc: {hid} {tier_name} {model}: timeout", file=sys.stderr)
            elif rc != 0:
                model_record["status"] = "failed"
                model_record["error"] = "nonzero-exit"
                harness_failed = True
                print(
                    f"formal-genmc: {hid} {tier_name} {model}: exit code {rc}",
                    file=sys.stderr,
                )
            else:
                parsed, error = parse_verification_output(output, allowed_warnings)
                if error is not None:
                    model_record["status"] = "failed"
                    model_record["error"] = error
                    harness_failed = True
                    print(
                        f"formal-genmc: {hid} {tier_name} {model}: {error}",
                        file=sys.stderr,
                    )
                else:
                    model_record["complete"] = parsed["complete"]
                    model_record["blocked"] = parsed["blocked"]
                    model_record["warnings"] = parsed["warnings"]
                    if parsed["complete"] != expected_complete:
                        model_record["status"] = "failed"
                        model_record["error"] = (
                            f"complete mismatch: expected {expected_complete} got {parsed['complete']}"
                        )
                        harness_failed = True
                        print(
                            f"formal-genmc: {hid} {tier_name} {model}: "
                            f"{model_record['error']}",
                            file=sys.stderr,
                        )
                    elif parsed["blocked"] != expected_blocked:
                        model_record["status"] = "failed"
                        model_record["error"] = (
                            f"blocked mismatch: expected {expected_blocked} got {parsed['blocked']}"
                        )
                        harness_failed = True
                        print(
                            f"formal-genmc: {hid} {tier_name} {model}: "
                            f"{model_record['error']}",
                            file=sys.stderr,
                        )
                    else:
                        print(
                            f"formal-genmc: {hid} {tier_name} {model}: passed "
                            f"(complete={parsed['complete']}, blocked={parsed['blocked']})"
                        )
            harness_record["models"][model] = model_record

        if mutation_requested:
            for mutation in harness.get("mutations", []):
                patch_name = mutation["patch"]
                patch_path = MUTATION_DIR / patch_name
                mutation_record = {
                    "patch": patch_name,
                    "summary": mutation.get("summary", ""),
                    "status": "killed",
                    "models": {},
                }
                temp_root = Path(
                    tempfile.mkdtemp(prefix="zom-genmc-mutation.", dir=str(output_dir))
                )
                try:
                    shutil.copytree(REPO_ROOT / "runtime", temp_root / "runtime")
                    shutil.copytree(SCRIPT_DIR, temp_root / "tests" / "formal" / "genmc")
                    patch_tool = shutil.which("patch")
                    if patch_tool is not None:
                        patch_proc = subprocess.run(
                            [patch_tool, "--batch", "--forward", "-p1", "-d", str(temp_root)],
                            input=patch_path.read_bytes(),
                            capture_output=True,
                        )
                    else:
                        patch_proc = subprocess.run(
                            ["git", "-c", "safe.directory=*", "apply", "-p1", str(patch_path)],
                            cwd=str(temp_root),
                            capture_output=True,
                            stdin=subprocess.DEVNULL,
                        )
                    if patch_proc.returncode != 0:
                        mutation_record["status"] = "error"
                        mutation_record["error"] = "patch failed to apply"
                        harness_failed = True
                        print(
                            f"formal-genmc: {hid} mutation {patch_name}: patch failed to apply",
                            file=sys.stderr,
                        )
                    else:
                        mutated_harness = (
                            temp_root / "tests" / "formal" / "genmc" / "harnesses" / harness["harness"]
                        )
                        mutated_include = temp_root / "tests" / "formal" / "genmc" / "stubs" / "include"
                        for model in ("rc11", "imm"):
                            command = build_command(
                                genmc_bin,
                                model,
                                tier,
                                harness,
                                harness.get("clang_flags", []),
                                temp_root,
                                mutated_harness,
                                mutated_include,
                            )
                            log_name = (
                                f"{hid}-mutation-{Path(patch_name).stem}-{tier_name}-{model}.log"
                            )
                            log_path = logs_dir / log_name
                            rc, output, timed_out = run_genmc(command, timeout_seconds)
                            log_path.write_text(output, encoding="utf-8")
                            model_record = {
                                "exit_code": rc,
                                "log": f"logs/{log_name}",
                            }
                            if timed_out:
                                model_record["status"] = "error"
                                model_record["error"] = "timeout"
                                harness_failed = True
                                mutation_record["status"] = "error"
                                print(
                                    f"formal-genmc: {hid} mutation {patch_name} {model}: timeout",
                                    file=sys.stderr,
                                )
                            elif rc != 42:
                                model_record["status"] = "error"
                                model_record["error"] = f"expected exit 42 got {rc}"
                                harness_failed = True
                                mutation_record["status"] = "error"
                                print(
                                    f"formal-genmc: {hid} mutation {patch_name} {model}: "
                                    f"expected exit 42 got {rc}",
                                    file=sys.stderr,
                                )
                            else:
                                parsed, error = parse_mutation_output(
                                    output, tier["allowed_warnings"][model]
                                )
                                if error is not None:
                                    model_record["status"] = "error"
                                    model_record["error"] = error
                                    harness_failed = True
                                    mutation_record["status"] = "error"
                                    print(
                                        f"formal-genmc: {hid} mutation {patch_name} {model}: {error}",
                                        file=sys.stderr,
                                    )
                                else:
                                    model_record["status"] = "killed"
                                    model_record["error_type"] = parsed["error"]
                                    print(
                                        f"formal-genmc: {hid} mutation {patch_name} {model}: "
                                        f"killed ({parsed['error']})"
                                    )
                            mutation_record["models"][model] = model_record
                finally:
                    shutil.rmtree(temp_root, ignore_errors=True)
                harness_record["mutations"].append(mutation_record)

        harness_record["duration_seconds"] = int(round(time.time() - harness_start))
        if harness_failed:
            harness_record["status"] = "failed"
            overall_failed = True
        harness_records.append(harness_record)

    duration_seconds = int(round(time.time() - run_start))
    final_status = "failed" if overall_failed else "passed"
    manifest_sha = sha256_bytes(MANIFEST.read_bytes())
    binary_sha = sha256_bytes(Path(genmc_bin).read_bytes()) if Path(genmc_bin).is_file() else ""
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
        "tool": {
            "name": "genmc",
            "release_line": version_line,
            "binary": genmc_bin,
            "binary_sha256": binary_sha,
        },
        "repository": {
            "head": head,
            "dirty": bool(status_output.strip()),
        },
        "harnesses": harness_records,
    }
    receipt_path = output_dir / "assurance-run.json"
    receipt_path.write_text(
        json.dumps(receipt, indent=2, sort_keys=True, ensure_ascii=True) + "\n",
        encoding="utf-8",
    )
    print(f"receipt: {receipt_path}")
    if overall_failed:
        print("formal-genmc: run FAILED", file=sys.stderr)
        return 1
    print("formal-genmc: run passed")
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
    if command == "run":
        return run_command(rest)
    print(f"formal-genmc: unknown subcommand: {command}", file=sys.stderr)
    usage()
    return 2


sys.exit(main())
PY
