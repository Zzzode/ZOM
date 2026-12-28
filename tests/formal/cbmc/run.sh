#!/usr/bin/env bash
# Bounded CBMC proof bundle runner for RFC 0071 Track A Layer 1 Stage 1a-0, Stage 1a-1, and Stage 1a-2.
#
# Subcommands:
#   list
#   verify-manifest
#   run --tier tier0|tier1 [--harness NAME] [--mutation]
#
# Exit codes: 0 success, 1 verification or contract failure, 2 usage or
# missing or unsupported tool configuration. Every failure is closed: no
# harness, entry, or mutation may be silently skipped.

set -u
set -o pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../../.." && pwd)"
MANIFEST="$REPO_ROOT/tests/formal/assurance-manifest.json"
HARNESS_DIR="$SCRIPT_DIR/harnesses"
STUB_DIR="$SCRIPT_DIR/stubs"
MUTATION_DIR="$SCRIPT_DIR/mutations"

EXPECTED_UBUNTU_24_SHA256="b3721aa541038384d7801ea3aeabbcddc3e8845ac8f1cbff637cf8dec7481ac8"
EXPECTED_UBUNTU_22_SHA256="de9fa1cc4cf51c493e708a1c7608b192ad4956717b684d9c4501e22fd22d88a0"

usage() {
  echo "usage: $0 list | verify-manifest | run --tier tier0|tier1 [--harness NAME] [--mutation]" >&2
}

find_python() {
  if ! command -v python3 >/dev/null 2>&1; then
    echo "formal-cbmc: python3 is required" >&2
    return 2
  fi
  return 0
}

verify_manifest() {
  find_python || return 2
  if [ ! -f "$MANIFEST" ]; then
    echo "formal-cbmc: manifest missing: $MANIFEST" >&2
    return 2
  fi
  python3 - "$MANIFEST" "$SCRIPT_DIR" "$EXPECTED_UBUNTU_24_SHA256" "$EXPECTED_UBUNTU_22_SHA256" <<'PY'
import json
import os
import re
import sys

manifest_path, script_dir, expected_24, expected_22 = sys.argv[1:5]
raw = open(manifest_path, "rb").read()
errors = []

def fail(message):
    errors.append(message)

try:
    text = raw.decode("ascii")
except UnicodeDecodeError:
    print("manifest contract FAIL: non-ASCII content", file=sys.stderr)
    sys.exit(1)
try:
    data = json.loads(text)
except json.JSONDecodeError as error:
    print(f"manifest contract FAIL: invalid JSON: {error}", file=sys.stderr)
    sys.exit(1)

canonical = json.dumps(data, indent=2, sort_keys=True, ensure_ascii=True) + "\n"
if canonical != text:
    fail("manifest is not canonical deterministic JSON (sorted keys, two-space indent, ASCII)")

# The unified manifest carries the RFC 0070 Layer 4 specifications entry
# alongside the CBMC harness contract. That entry owns a repository-relative
# specification directory, a pinned tool URL, and TCB prose that may contain
# path separators; keys and every other manifest field remain path-separator
# free, and backslashes are rejected everywhere.
def check_path_separators(value, top_key=None):
    if isinstance(value, dict):
        for child_key, child in value.items():
            if "/" in child_key or "\\" in child_key:
                fail("manifest contains a path separator")
            check_path_separators(child, child_key if top_key is None else top_key)
    elif isinstance(value, list):
        for child in value:
            check_path_separators(child, top_key)
    elif isinstance(value, str):
        if "\\" in value or (top_key != "specifications" and "/" in value):
            fail("manifest contains a path separator")

check_path_separators(data)
if re.search(r"\d{4}-\d{2}-\d{2}", text):
    fail("manifest contains an ISO timestamp")
if re.search(r"(?i)(?<![A-Za-z0-9_.-])v[0-9]+\b(?!\.[0-9])", text):
    fail("manifest contains an internal version token")
if re.search(r"\b[A-Za-z0-9_]*V[0-9]+\b", text):
    fail("manifest contains an API generation token")
if re.search(r"\b[0-9a-f]{40}\b", text):
    fail("manifest contains a 40-hex commit SHA")

FORBIDDEN_KEYS = {
    "version", "schema_version", "schemaVersion", "release_version", "releaseVersion",
    "format_version", "protocol_version", "timestamp", "created_at", "updated_at",
    "path", "paths", "commit", "commit_sha", "head", "revision",
}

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

if data.get("contract") != "zom-assurance-manifest":
    fail("unexpected contract identifier")

tools = data.get("tools", {})
cbmc = tools.get("cbmc", {})
if cbmc.get("release") != "6.11.0":
    fail("CBMC release is not pinned to 6.11.0")
artifacts = {item.get("platform"): item.get("sha256") for item in cbmc.get("artifacts", [])}
if artifacts.get("ubuntu-24.04") != expected_24:
    fail("manifest ubuntu-24.04 CBMC digest does not match the pinned official digest")
if artifacts.get("ubuntu-22.04") != expected_22:
    fail("manifest ubuntu-22.04 CBMC digest does not match the pinned official digest")

harness_dir = os.path.join(script_dir, "harnesses")
stub_dir = os.path.join(script_dir, "stubs")
mutation_dir = os.path.join(script_dir, "mutations")
harness_files = sorted(name[:-2] for name in os.listdir(harness_dir) if name.endswith(".c"))
manifest_ids = [item.get("id") for item in data.get("harnesses", [])]
if isinstance(harness_files, list) and sorted(manifest_ids) != harness_files:
    fail("manifest harness ids do not match harness source files")

referenced_patches = set()
referenced_stubs = set()
for harness in data.get("harnesses", []):
    hid = harness.get("id", "<missing>")
    for field in ("component", "layer", "verdict"):
        if not isinstance(harness.get(field), str) or not harness.get(field):
            fail(f"{hid}: missing {field}")
    tiers = harness.get("tiers", [])
    if not tiers or any(tier not in ("tier0", "tier1") for tier in tiers):
        fail(f"{hid}: invalid tiers")
    if not harness.get("safety_checks"):
        fail(f"{hid}: missing safety checks")
    if not isinstance(harness.get("object_bits"), int) or harness["object_bits"] <= 0:
        fail(f"{hid}: invalid object bits")
    if not isinstance(harness.get("unwind_default"), int) or harness["unwind_default"] <= 0:
        fail(f"{hid}: invalid unwind default")
    for source in harness.get("sources", []):
        found = False
        for directory, _, files in os.walk(os.path.join(script_dir, "..", "..", "..", "runtime")):
            if source in files:
                found = True
                break
        if not found:
            fail(f"{hid}: source file not found under runtime: {source}")
    for stub in harness.get("stubs", []):
        referenced_stubs.add(stub)
        if not os.path.isfile(os.path.join(stub_dir, stub)):
            fail(f"{hid}: stub file missing: {stub}")
    entries = harness.get("entries", [])
    if not entries:
        fail(f"{hid}: no entries")
    functions = set()
    for entry in entries:
        function = entry.get("function")
        if not function or function in functions:
            fail(f"{hid}: invalid or duplicate entry function {function}")
        functions.add(function)
        covers = entry.get("covers", [])
        if not covers or len(set(covers)) != len(covers):
            fail(f"{hid}: entry {function} has invalid covers")
    mutation = harness.get("mutation", {})
    patch = mutation.get("patch")
    if not patch or not os.path.isfile(os.path.join(mutation_dir, patch)):
        fail(f"{hid}: mutation patch missing")
    else:
        referenced_patches.add(patch)
    if mutation.get("entry") not in functions:
        fail(f"{hid}: mutation entry is not a harness entry")
    if mutation.get("expect") != "nonzero-exit":
        fail(f"{hid}: mutation expectation must be nonzero-exit")

actual_patches = sorted(name for name in os.listdir(mutation_dir) if name.endswith(".patch"))
if sorted(referenced_patches) != actual_patches:
    fail("manifest mutation patches do not match mutation patch files")
actual_stubs = sorted(name for name in os.listdir(stub_dir) if name.endswith(".c"))
if sorted(referenced_stubs) != actual_stubs:
    fail("manifest stubs do not match stub source files")

deferred = json.dumps(data.get("deferred_components", []))
for token in ("RFC 0063", "RFC 0064"):
    if token not in deferred:
        fail(f"deferred_components missing {token}")
if "freestanding-allocator" in deferred or "freestanding-alloc.c" in deferred:
    fail("deferred_components must not list the freestanding allocator after Stage 1a-1")
for token in ("task-*", "task-linux.c", "task-darwin.c", "task.h",
              "trampoline-linux.S"):
    if token in deferred:
        fail(f"deferred_components must not list the task runtime after Stage 1a-2: {token}")
freestanding_harnesses = [
    harness for harness in data.get("harnesses", [])
    if "freestanding-alloc.c" in harness.get("sources", [])
]
if not freestanding_harnesses:
    fail("manifest does not register a freestanding allocator harness")
task_linux_harnesses = [
    harness for harness in data.get("harnesses", [])
    if "task-linux.c" in harness.get("sources", [])
]
if not task_linux_harnesses:
    fail("manifest does not register a task-linux harness")
task_darwin_harnesses = [
    harness for harness in data.get("harnesses", [])
    if "task-darwin.c" in harness.get("sources", [])
]
if not task_darwin_harnesses:
    fail("manifest does not register a task-darwin harness")

if errors:
    for error in errors:
        print(f"manifest contract FAIL: {error}", file=sys.stderr)
    sys.exit(1)
print("manifest contract OK")
PY
}

list_harnesses() {
  find_python || return 2
  python3 - "$MANIFEST" <<'PY'
import json, sys
try:
    data = json.load(open(sys.argv[1], encoding="ascii"))
except Exception as error:
    print(f"formal-cbmc: cannot read manifest: {error}", file=sys.stderr)
    sys.exit(2)
for harness in data["harnesses"]:
    entries = ",".join(entry["function"] for entry in harness["entries"])
    print(f"{harness['id']}\t{','.join(harness['tiers'])}\tentries={entries}\tmutation={harness['mutation']['patch']}")
PY
}

manifest_harness_ids_for_tier() {
  python3 - "$MANIFEST" "$1" <<'PY'
import json, sys
data = json.load(open(sys.argv[1], encoding="ascii"))
tier = sys.argv[2]
for harness in data["harnesses"]:
    if tier in harness.get("tiers", []):
        print(harness["id"])
PY
}

manifest_dump_harness() {
  python3 - "$MANIFEST" "$1" <<'PY'
import json, sys
data = json.load(open(sys.argv[1], encoding="ascii"))
harness = next((item for item in data["harnesses"] if item["id"] == sys.argv[2]), None)
if harness is None:
    sys.exit(3)
print("id=" + harness["id"])
print("stubs=" + ";".join(harness.get("stubs", [])))
print("defines=" + ";".join(harness.get("defines", [])))
print("object_bits=" + str(harness["object_bits"]))
print("unwind_default=" + str(harness["unwind_default"]))
print("unwindset=" + str(harness.get("unwindset", "")))
print("safety_checks=" + ";".join(harness.get("safety_checks", [])))
for entry in harness.get("entries", []):
    print("entry|" + entry["function"] + "|" + ",".join(entry.get("defines", [])) + "|" + ",".join(entry.get("covers", [])))
mutation = harness.get("mutation", {})
print("mutation_patch=" + str(mutation.get("patch", "")))
print("mutation_entry=" + str(mutation.get("entry", "")))
print("mutation_summary=" + str(mutation.get("summary", "")))
PY
}

manifest_has_harness() {
  python3 - "$MANIFEST" "$1" <<'PY'
import json, sys
data = json.load(open(sys.argv[1], encoding="ascii"))
sys.exit(0 if any(item["id"] == sys.argv[2] for item in data["harnesses"]) else 1)
PY
}

check_cbmc_tool() {
  if [ -z "${CBMC_BIN:-}" ]; then
    echo "formal-cbmc: CBMC_BIN is not set" >&2
    return 2
  fi
  if [ ! -x "$CBMC_BIN" ]; then
    echo "formal-cbmc: CBMC_BIN is not executable: $CBMC_BIN" >&2
    return 2
  fi
  local version_line
  version_line="$("$CBMC_BIN" --version 2>&1)"
  if [ $? -ne 0 ]; then
    echo "formal-cbmc: CBMC_BIN --version failed" >&2
    return 2
  fi
  case "$version_line" in
    "6.11.0 (cbmc-6.11.0)"*) ;;
    *)
      echo "formal-cbmc: CBMC_BIN is not CBMC 6.11.0: $version_line" >&2
      return 2
      ;;
  esac
  local help_text
  help_text="$("$CBMC_BIN" --help 2>&1)"
  if [ $? -ne 0 ]; then
    echo "formal-cbmc: CBMC_BIN --help failed" >&2
    return 2
  fi
  for required in "--cover CC" "--unwinding-assertions" "--unwindset" "--bounds-check" "--pointer-check" "--div-by-zero-check" "--signed-overflow-check" "--unsigned-overflow-check" "--conversion-check" "--undefined-shift-check" "--slice-formula" "--arch" "--object-bits"; do
    if ! printf '%s\n' "$help_text" | grep -F -q -- "$required"; then
      echo "formal-cbmc: CBMC_BIN does not support required option: $required" >&2
      return 2
    fi
  done
  if ! printf '%s\n' "$help_text" | grep -F -q -- "cannot be used"; then
    echo "formal-cbmc: CBMC_BIN does not document the --cover and --unwinding-assertions separation" >&2
    return 2
  fi
  return 0
}

safety_flag_for_check() {
  case "$1" in
    bounds) echo "--bounds-check" ;;
    pointer) echo "--pointer-check" ;;
    div-by-zero) echo "--div-by-zero-check" ;;
    signed-overflow) echo "--signed-overflow-check" ;;
    unsigned-overflow) echo "--unsigned-overflow-check" ;;
    conversion) echo "--conversion-check" ;;
    undefined-shift) echo "--undefined-shift-check" ;;
    *) echo "" ;;
  esac
}

build_cbmc_base() {
  local source_root="$1"
  local harness_id="$2"
  local object_bits="$3"
  local unwind_default="$4"
  local unwindset="$5"
  local safety_checks="$6"
  local common_defines="$7"
  local entry_defines="$8"
  local function_name="$9"
  local harness_stubs="${10}"

  BASE_CMD=("$CBMC_BIN" --slice-formula --function "$function_name" -I "$source_root"
    --arch x86_64 --object-bits "$object_bits" --unwind "$unwind_default")
  if [ -n "$unwindset" ]; then
    BASE_CMD+=(--unwindset "$unwindset")
  fi
  local define
  if [ -n "$common_defines" ]; then
    IFS=';' read -r -a _defines <<< "$common_defines"
    for define in "${_defines[@]}"; do
      [ -n "$define" ] && BASE_CMD+=("-D$define")
    done
  fi
  if [ -n "$entry_defines" ]; then
    IFS=',' read -r -a _edefines <<< "$entry_defines"
    for define in "${_edefines[@]}"; do
      [ -n "$define" ] && BASE_CMD+=("-D$define")
    done
  fi
  local check flag
  IFS=';' read -r -a _checks <<< "$safety_checks"
  for check in "${_checks[@]}"; do
    flag="$(safety_flag_for_check "$check")"
    if [ -z "$flag" ]; then
      echo "formal-cbmc: unknown safety check in manifest: $check" >&2
      return 2
    fi
    BASE_CMD+=("$flag")
  done
  BASE_CMD+=("$source_root/tests/formal/cbmc/harnesses/$harness_id.c")
  local stub
  IFS=';' read -r -a _stubs <<< "$harness_stubs"
  for stub in "${_stubs[@]}"; do
    [ -n "$stub" ] && BASE_CMD+=("$source_root/tests/formal/cbmc/stubs/$stub")
  done
  return 0
}

check_pass1_log() {
  local log="$1"
  local rc="$2"
  if [ "$rc" -ne 0 ]; then
    return 1
  fi
  if ! grep -F -q "VERIFICATION SUCCESSFUL" "$log"; then
    return 1
  fi
  if grep -F -q "FAILURE" "$log"; then
    return 1
  fi
  return 0
}

check_cover_json() {
  local json_path="$1"
  local expected_csv="$2"
  python3 - "$json_path" "$expected_csv" <<'PY'
import json, sys
path, expected_csv = sys.argv[1], sys.argv[2]
expected = [item for item in expected_csv.split(",") if item]
try:
    data = json.load(open(path, encoding="utf-8"))
except Exception as error:
    print(f"cover evidence parse error: {error}", file=sys.stderr)
    sys.exit(1)
goals = {}
for item in data:
    if isinstance(item, dict) and "goals" in item:
        for goal in item["goals"]:
            goals[goal.get("goal")] = goal.get("status")
problems = []
if not expected:
    problems.append("no expected cover goals")
for goal in expected:
    if goals.get(goal) != "satisfied":
        problems.append(f"expected cover {goal} status {goals.get(goal)}")
for goal, status in goals.items():
    if goal not in expected:
        problems.append(f"unexpected cover {goal} status {status}")
    elif status != "satisfied":
        problems.append(f"unsatisfied cover {goal} status {status}")
if problems:
    for problem in problems:
        print(problem, file=sys.stderr)
    sys.exit(1)
print(f"cover goals satisfied: {len(expected)}")
PY
}

run_selected_harness() {
  local harness_id="$1"
  local mutation_requested="$2"
  local output_dir="$3"
  local logs_dir="$output_dir/logs"

  local id="" stubs="" defines="" object_bits="" unwind_default="" unwindset="" safety_checks=""
  local mutation_patch="" mutation_entry="" mutation_summary=""
  local entries=()
  local line
  while IFS= read -r line; do
    case "$line" in
      id=*) id="${line#id=}" ;;
      stubs=*) stubs="${line#stubs=}" ;;
      defines=*) defines="${line#defines=}" ;;
      object_bits=*) object_bits="${line#object_bits=}" ;;
      unwind_default=*) unwind_default="${line#unwind_default=}" ;;
      unwindset=*) unwindset="${line#unwindset=}" ;;
      safety_checks=*) safety_checks="${line#safety_checks=}" ;;
      entry\|*) entries+=("$line") ;;
      mutation_patch=*) mutation_patch="${line#mutation_patch=}" ;;
      mutation_entry=*) mutation_entry="${line#mutation_entry=}" ;;
      mutation_summary=*) mutation_summary="${line#mutation_summary=}" ;;
    esac
  done < <(manifest_dump_harness "$harness_id")

  if [ -z "$id" ]; then
    echo "formal-cbmc: harness not found in manifest: $harness_id" >&2
    return 2
  fi

  local harness_start
  harness_start="$(date +%s)"
  local harness_failed=0
  local entries_json="[]"
  local entry_line
  for entry_line in "${entries[@]}"; do
    local tag function_name entry_defines entry_covers
    IFS='|' read -r tag function_name entry_defines entry_covers <<< "$entry_line"
    local pass1_log="$logs_dir/$id-$function_name-pass1.log"
    local cover_json="$logs_dir/$id-$function_name-cover.json"
    local pass1_status="passed"
    local cover_status="passed"

    build_cbmc_base "$REPO_ROOT" "$id" "$object_bits" "$unwind_default" "$unwindset" "$safety_checks" "$defines" "$entry_defines" "$function_name" "$stubs" || return 2
    local -a pass1_cmd=("${BASE_CMD[@]}" --unwinding-assertions)
    local rc=0
    "${pass1_cmd[@]}" >"$pass1_log" 2>&1 || rc=$?
    if ! check_pass1_log "$pass1_log" "$rc"; then
      pass1_status="failed"
      harness_failed=1
    fi

    local -a cover_cmd=("${BASE_CMD[@]}" -DZOM_CBMC_COVER_PASS=1 --cover cover --json-ui)
    rc=0
    "${cover_cmd[@]}" >"$cover_json" 2>&1 || rc=$?
    if [ "$rc" -ne 0 ] || ! check_cover_json "$cover_json" "$entry_covers" >"$logs_dir/$id-$function_name-cover.status" 2>&1; then
      cover_status="failed"
      harness_failed=1
    fi

    if ! entries_json="$(python3 - "$entries_json" "$function_name" "$pass1_status" "$cover_status" "$id-$function_name-pass1.log" "$id-$function_name-cover.json" "$entry_covers" <<'PY'
import json, sys
current = json.loads(sys.argv[1])
current.append({
  "function": sys.argv[2],
  "pass1": {"status": sys.argv[3], "log": sys.argv[5]},
  "pass2": {
    "status": sys.argv[4],
    "log": sys.argv[6],
    "covers": [cover for cover in sys.argv[7].split(",") if cover],
  },
})
print(json.dumps(current))
PY
)"; then
      echo "formal-cbmc: failed to record entry metadata for $id/$function_name" >&2
      return 1
    fi
  done

  local mutation_status="not-requested"
  local mutation_log=""
  local mutation_entry_defines=""
  local mutation_function="$mutation_entry"
  if [ "$mutation_requested" -eq 1 ]; then
    if [ -z "$mutation_patch" ] || [ -z "$mutation_function" ]; then
      echo "formal-cbmc: harness $id has no mutation contract" >&2
      return 2
    fi
    for entry_line in "${entries[@]}"; do
      local tag function_name entry_defines entry_covers
      IFS='|' read -r tag function_name entry_defines entry_covers <<< "$entry_line"
      if [ "$function_name" = "$mutation_function" ]; then
        mutation_entry_defines="$entry_defines"
      fi
    done
    if [ -z "$mutation_entry_defines" ]; then
      # An entry may legitimately have no extra defines; verify the function exists.
      local found_mutation_entry=0
      for entry_line in "${entries[@]}"; do
        local tag function_name entry_defines entry_covers
        IFS='|' read -r tag function_name entry_defines entry_covers <<< "$entry_line"
        [ "$function_name" = "$mutation_function" ] && found_mutation_entry=1
      done
      if [ "$found_mutation_entry" -ne 1 ]; then
        echo "formal-cbmc: mutation entry $mutation_function missing for $id" >&2
        return 2
      fi
    fi
    mutation_log="$logs_dir/$id-mutation-${mutation_function}.log"
    local patch_file="$MUTATION_DIR/$mutation_patch"
    if [ ! -f "$patch_file" ]; then
      echo "formal-cbmc: mutation patch missing: $patch_file" >&2
      return 2
    fi
    local temp_root
    temp_root="$(mktemp -d "${TMPDIR:-/tmp}/zom-formal-mutation.XXXXXX")" || return 2
    mkdir -p "$temp_root/runtime" "$temp_root/tests/formal"
    cp -R "$REPO_ROOT/runtime/." "$temp_root/runtime/" || { rm -rf "$temp_root"; return 2; }
    cp -R "$SCRIPT_DIR" "$temp_root/tests/formal/cbmc" || { rm -rf "$temp_root"; return 2; }
    local patch_log="$logs_dir/$id-mutation-${mutation_function}-patch.log"
    if ! patch --batch --forward -p1 -d "$temp_root" <"$patch_file" >"$patch_log" 2>&1; then
      echo "formal-cbmc: mutation patch failed to apply: $mutation_patch" >&2
      rm -rf "$temp_root"
      return 2
    fi
    build_cbmc_base "$temp_root" "$id" "$object_bits" "$unwind_default" "$unwindset" "$safety_checks" "$defines" "$mutation_entry_defines" "$mutation_function" "$stubs" || { rm -rf "$temp_root"; return 2; }
    local -a mutation_cmd=("${BASE_CMD[@]}" --unwinding-assertions)
    local mutation_rc=0
    "${mutation_cmd[@]}" >"$mutation_log" 2>&1 || mutation_rc=$?
    rm -rf "$temp_root"
    if [ "$mutation_rc" -ne 0 ] && grep -F -q "VERIFICATION FAILED" "$mutation_log"; then
      mutation_status="killed"
    elif [ "$mutation_rc" -eq 0 ] && grep -F -q "VERIFICATION SUCCESSFUL" "$mutation_log"; then
      mutation_status="survived"
      harness_failed=1
    else
      mutation_status="error"
      harness_failed=1
    fi
  fi

  local harness_end harness_seconds
  harness_end="$(date +%s)"
  harness_seconds=$((harness_end - harness_start))
  local harness_status="passed"
  if [ "$harness_failed" -ne 0 ]; then
    harness_status="failed"
  fi

  if ! python3 - "$RUN_STATE_FILE" "$id" "$harness_status" "$harness_seconds" "$entries_json" "$mutation_status" "$mutation_patch" "$mutation_function" "$mutation_summary" "${mutation_log:-}" <<'PY'
import json, sys
state_path, hid, status, seconds, entries_json, mstatus, mpatch, mentry, msummary, mlog = sys.argv[1:11]
state = json.load(open(state_path, encoding="utf-8"))
state["harnesses"].append({
  "id": hid,
  "status": status,
  "duration_seconds": int(seconds),
  "entries": json.loads(entries_json),
  "mutation": {
    "patch": mpatch,
    "entry": mentry,
    "summary": msummary,
    "status": mstatus,
    "log": mlog,
  },
})
json.dump(state, open(state_path, "w", encoding="utf-8"), indent=2, sort_keys=True)
PY
  then
    echo "formal-cbmc: failed to update run state for $id" >&2
    return 1
  fi
  if [ "$harness_failed" -ne 0 ]; then
    return 1
  fi
  return 0
}

run_command() {
  local tier="" harness_filter="" mutation_requested=0
  while [ $# -gt 0 ]; do
    case "$1" in
      --tier)
        [ $# -ge 2 ] || { usage; return 2; }
        tier="$2"
        shift 2
        ;;
      --tier=*)
        tier="${1#--tier=}"
        shift
        ;;
      --harness)
        [ $# -ge 2 ] || { usage; return 2; }
        harness_filter="$2"
        shift 2
        ;;
      --harness=*)
        harness_filter="${1#--harness=}"
        shift
        ;;
      --mutation)
        mutation_requested=1
        shift
        ;;
      *)
        echo "formal-cbmc: unknown option: $1" >&2
        usage
        return 2
        ;;
    esac
  done
  if [ "$tier" != "tier0" ] && [ "$tier" != "tier1" ]; then
    echo "formal-cbmc: --tier must be tier0 or tier1" >&2
    return 2
  fi
  find_python || return 2
  verify_manifest || return $?
  if [ -n "$harness_filter" ]; then
    if ! manifest_has_harness "$harness_filter"; then
      echo "formal-cbmc: unknown harness: $harness_filter" >&2
      return 2
    fi
  fi
  check_cbmc_tool || return 2

  local output_dir="${ZOM_FORMAL_OUTPUT_DIR:-$REPO_ROOT/../zom-formal-output}"
  local repo_real output_real
  repo_real="$(cd "$REPO_ROOT" && pwd -P)" || return 2
  if ! output_real="$(python3 - "$output_dir" <<'PY'
import os, sys
print(os.path.realpath(os.path.abspath(sys.argv[1])))
PY
)"; then
    echo "formal-cbmc: cannot resolve ZOM_FORMAL_OUTPUT_DIR: $output_dir" >&2
    return 2
  fi
  case "$output_real/" in
    "$repo_real"/*)
      echo "formal-cbmc: ZOM_FORMAL_OUTPUT_DIR must be outside the repository" >&2
      return 2
      ;;
  esac
  mkdir -p "$output_dir/logs" || return 2

  local selected_ids=()
  local harness_id
  if [ -n "$harness_filter" ]; then
    selected_ids+=("$harness_filter")
  else
    while IFS= read -r harness_id; do
      [ -n "$harness_id" ] && selected_ids+=("$harness_id")
    done < <(manifest_harness_ids_for_tier "$tier")
  fi
  if [ "${#selected_ids[@]}" -eq 0 ]; then
    echo "formal-cbmc: no harnesses selected for $tier" >&2
    return 2
  fi

  local run_start run_started_utc
  run_start="$(date +%s)"
  run_started_utc="$(date -u +%Y-%m-%dT%H:%M:%SZ)"
  RUN_STATE_FILE="$output_dir/.assurance-run-state.$$.json"
  if ! python3 - "$RUN_STATE_FILE" <<'PY'
import json, sys
json.dump({"harnesses": []}, open(sys.argv[1], "w", encoding="utf-8"))
PY
  then
    echo "formal-cbmc: failed to initialize run state: $RUN_STATE_FILE" >&2
    return 1
  fi
  local overall_status=0
  for harness_id in "${selected_ids[@]}"; do
    echo "formal-cbmc: running $harness_id ($tier)"
    if ! run_selected_harness "$harness_id" "$mutation_requested" "$output_dir"; then
      overall_status=1
    fi
  done
  local run_end run_seconds
  run_end="$(date +%s)"
  run_seconds=$((run_end - run_start))

  local manifest_sha cbmc_version cbmc_bin_sha repo_head repo_dirty receipt_path
  receipt_path="$output_dir/assurance-run.json"
  manifest_sha="$(sha256sum "$MANIFEST" | awk '{print $1}')"
  cbmc_version="$("$CBMC_BIN" --version 2>&1 | head -n 1)"
  cbmc_bin_sha="$(sha256sum "$CBMC_BIN" | awk '{print $1}')"
  repo_head="$(git -C "$REPO_ROOT" rev-parse HEAD 2>/dev/null || echo unknown)"
  if [ -n "$(git -C "$REPO_ROOT" status --porcelain 2>/dev/null)" ]; then
    repo_dirty="true"
  else
    repo_dirty="false"
  fi
  local final_status="passed"
  [ "$overall_status" -ne 0 ] && final_status="failed"
  if ! python3 - "$RUN_STATE_FILE" "$receipt_path" "$manifest_sha" "$tier" "$mutation_requested" "$run_started_utc" "$run_seconds" "$final_status" "$cbmc_version" "$CBMC_BIN" "$cbmc_bin_sha" "$repo_head" "$repo_dirty" <<'PY'
import json, sys
state_path, receipt_path, manifest_sha, tier, mutation_requested, started, seconds, status, cbmc_version, cbmc_bin, cbmc_bin_sha, repo_head, repo_dirty = sys.argv[1:14]
state = json.load(open(state_path, encoding="utf-8"))
receipt = {
  "contract": "zom-assurance-run",
  "status": status,
  "tier": tier,
  "mutation_requested": mutation_requested == "1",
  "started_utc": started,
  "duration_seconds": int(seconds),
  "manifest_sha256": manifest_sha,
  "tool": {
    "name": "cbmc",
    "release_line": cbmc_version,
    "binary": cbmc_bin,
    "binary_sha256": cbmc_bin_sha,
  },
  "repository": {
    "head": repo_head,
    "dirty": repo_dirty == "true",
  },
  "harnesses": state["harnesses"],
}
json.dump(receipt, open(receipt_path, "w", encoding="utf-8"), indent=2, sort_keys=True)
print(f"receipt: {receipt_path}")
PY
  then
    echo "formal-cbmc: failed to write assurance receipt: $receipt_path" >&2
    rm -f "$RUN_STATE_FILE"
    return 1
  fi
  rm -f "$RUN_STATE_FILE"
  if [ ! -f "$receipt_path" ] || [ ! -s "$receipt_path" ]; then
    echo "formal-cbmc: assurance receipt missing or empty: $receipt_path" >&2
    return 1
  fi
  if [ "$overall_status" -ne 0 ]; then
    echo "formal-cbmc: run FAILED" >&2
    return 1
  fi
  echo "formal-cbmc: run passed"
  return 0
}

main() {
  if [ $# -lt 1 ]; then
    usage
    return 2
  fi
  local command="$1"
  shift
  case "$command" in
    list)
      find_python || return 2
      list_harnesses
      ;;
    verify-manifest)
      verify_manifest
      ;;
    run)
      run_command "$@"
      ;;
    *)
      echo "formal-cbmc: unknown subcommand: $command" >&2
      usage
      return 2
      ;;
  esac
}

main "$@"
exit $?
