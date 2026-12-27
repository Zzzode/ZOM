#!/usr/bin/env bash
# RFC 0071 Stage 4 Layer 4 model-checking and trace-validation gate.
#
# The runner never writes into the Git worktree.  TLC runs in a fresh
# build-local directory outside the repository, and the run receipt is written
# under $ZOM_FORMAL_OUTPUT_DIR (default /tmp/zom-formal-layer4).
set -u
set -o pipefail

SCRIPT_PATH="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_PATH/../../.." && pwd)"
MANIFEST="$ROOT/tests/formal/assurance-manifest.json"
SPEC_DIR="$ROOT/docs/formal/specs/rfc-0070-module-initialization"
MUTATION_DIR="$ROOT/tests/formal/rfc-0070/mutations"
TRACE_DIR="$SPEC_DIR/traces"
TRACE_MUTATION_DIR="$TRACE_DIR/mutation"
TRACE_GENERATOR="$ROOT/tests/formal/rfc-0070/trace-to-tla.py"

TIER=""
case "${1:-}" in
  --tier0) TIER="tier0" ;;
  --tier1) TIER="tier1" ;;
  *)
    echo "usage: $0 --tier0|--tier1" >&2
    exit 64
    ;;
esac
if [ "$#" -ne 1 ]; then
  echo "usage: $0 --tier0|--tier1" >&2
  exit 64
fi

OUTPUT_DIR="${ZOM_FORMAL_OUTPUT_DIR:-/tmp/zom-formal-layer4}"
WORK_DIR="${ZOM_FORMAL_WORK_DIR:-$OUTPUT_DIR/work-$TIER}"
JAR_PATH="${ZOM_FORMAL_TLA_JAR:-$HOME/.cache/zom-formal/tla/tla2tools.jar}"
RECEIPT_PATH="$OUTPUT_DIR/assurance-run.json"
RECEIPT="$RECEIPT_PATH"

if ! python3 -I - "$ROOT" "$OUTPUT_DIR" "$WORK_DIR" <<'PY'
import sys
from pathlib import Path

root = Path(sys.argv[1]).resolve(strict=False)
for label, value in (("ZOM_FORMAL_OUTPUT_DIR", sys.argv[2]), ("ZOM_FORMAL_WORK_DIR", sys.argv[3])):
    path = Path(value).resolve(strict=False)
    if path == root or root in path.parents:
        print(f"fail-closed: {label} must stay outside the Git worktree: {value}", file=sys.stderr)
        sys.exit(65)
PY
then
  exit 65
fi

LOG_DIR="$OUTPUT_DIR/logs-$TIER"
RESULTS_TSV="$OUTPUT_DIR/results-$TIER.tsv"

mkdir -p "$OUTPUT_DIR" "$WORK_DIR" "$LOG_DIR" \
  || { echo "fail-closed: cannot create output directories under $OUTPUT_DIR" >&2; exit 67; }
: > "$RESULTS_TSV" \
  || { echo "fail-closed: cannot initialize results file $RESULTS_TSV" >&2; exit 67; }

write_tool_failure_receipt() {
  local reason="$1" exit_code="$2"
  python3 -I - "$RECEIPT" "$TIER" "$reason" "$exit_code" <<'PY'
import json
import sys
from pathlib import Path

receipt, tier, reason, exit_code = sys.argv[1:5]
document = {
    "status": "failed",
    "tier": tier,
    "stage": "tool-identity",
    "reason": reason,
    "exit_code": int(exit_code),
}
Path(receipt).write_text(json.dumps(document, indent=2, sort_keys=True) + "\n", encoding="utf-8")
PY
}

FAILURES=0
COVER_HITS=0
PROTOCOL_MUTANTS_KILLED=0
TRACE_GOLDEN_PASSED=0
TRACE_MUTANTS_KILLED=0

record_result() {
  local kind="$1" name="$2" status="$3" exit_code="$4" detail="$5"
  printf '%s\t%s\t%s\t%s\t%s\n' "$kind" "$name" "$status" "$exit_code" "$detail" \
    >> "$RESULTS_TSV" \
    || { echo "fail-closed: cannot append result to $RESULTS_TSV" >&2; exit 67; }
}

fail_check() {
  local message="$1"
  echo "FAIL: $message" >&2
  FAILURES=$((FAILURES + 1))
}

manifest_value() {
  local field="$1"
  python3 -I - "$MANIFEST" "$field" <<'PY'
import json
import sys

manifest_path, field = sys.argv[1], sys.argv[2]
with open(manifest_path, "r", encoding="utf-8") as handle:
    data = json.load(handle)
entry = next(
    item
    for item in data["specifications"]
    if item["id"] == "rfc-0070-module-initialization"
)
print(entry["tla-plus-tlc"][field])
PY
}

EXPECTED_SHA="$(manifest_value sha256)" || {
  echo "fail-closed: cannot read pinned TLC SHA-256 from $MANIFEST" >&2
  exit 66
}
SOURCE_URL="$(manifest_value source_url)" || {
  echo "fail-closed: cannot read pinned TLC URL from $MANIFEST" >&2
  exit 66
}
RELEASE="$(manifest_value release)" || {
  echo "fail-closed: cannot read pinned TLC release from $MANIFEST" >&2
  exit 66
}

if [ ! -f "$JAR_PATH" ]; then
  echo "fail-closed: TLC jar is missing: $JAR_PATH" >&2
  echo "Install the pinned release ($RELEASE) from $SOURCE_URL and rerun." >&2
  record_result "tool" "tla2tools" "missing" "2" "jar missing"
  write_tool_failure_receipt "jar missing: $JAR_PATH" 2
  exit 2
fi

ACTUAL_SHA="$(sha256sum "$JAR_PATH" | awk '{print $1}')"
if [ "$ACTUAL_SHA" != "$EXPECTED_SHA" ]; then
  echo "fail-closed: TLC SHA-256 mismatch" >&2
  echo "  expected: $EXPECTED_SHA" >&2
  echo "  actual:   $ACTUAL_SHA" >&2
  echo "  path:     $JAR_PATH" >&2
  record_result "tool" "tla2tools" "digest-mismatch" "2" "$ACTUAL_SHA"
  write_tool_failure_receipt "digest mismatch: expected $EXPECTED_SHA actual $ACTUAL_SHA" 2
  exit 2
fi

TLC_HELP="$(java -cp "$JAR_PATH" tlc2.TLC -h 2>&1)"
if ! grep -q "TLC - provides model checking" <<<"$TLC_HELP"; then
  echo "fail-closed: pinned jar is not a runnable TLC distribution: $JAR_PATH" >&2
  record_result "tool" "tla2tools" "not-runnable" "3" "$JAR_PATH"
  write_tool_failure_receipt "jar not runnable: $JAR_PATH" 3
  exit 3
fi

echo "TLC identity verified: release=$RELEASE sha256=$ACTUAL_SHA"

if [ "$TIER" = "tier0" ]; then
  MODULE_BOUND=4
  DEPTH_BOUND=32
  MODEL_CONFIG="ModuleInitialization.cfg"
else
  MODULE_BOUND=5
  DEPTH_BOUND=64
  MODEL_CONFIG="ModuleInitializationTier1.cfg"
fi
ACTION_BOUND=8

cp "$SPEC_DIR"/*.tla "$WORK_DIR"/ \
  || { echo "fail-closed: cannot copy TLA+ specifications to $WORK_DIR" >&2; exit 67; }
cp "$SPEC_DIR/$MODEL_CONFIG" "$WORK_DIR"/ \
  || { echo "fail-closed: cannot copy $MODEL_CONFIG to $WORK_DIR" >&2; exit 67; }
cp "$SPEC_DIR/TraceReplay.cfg" "$WORK_DIR"/ \
  || { echo "fail-closed: cannot copy TraceReplay.cfg to $WORK_DIR" >&2; exit 67; }

run_tlc() {
  local spec_file="$1" config_file="$2" log_file="$3"
  (cd "$WORK_DIR" && java -XX:+UseParallelGC -cp "$JAR_PATH" tlc2.TLC \
      -config "$config_file" "$spec_file") >"$log_file" 2>&1
}

state_count() {
  local log_file="$1"
  sed -n 's/^\([0-9][0-9]*\) states generated, \([0-9][0-9]*\) distinct states found.*/\1 \2/p' "$log_file" | tail -n 1
}

echo "== Model check: $TIER =="
MODEL_LOG="$LOG_DIR/model-$TIER.log"
MODEL_EXIT=0
run_tlc "ModuleInitialization.tla" "$MODEL_CONFIG" "$MODEL_LOG" || MODEL_EXIT=$?
MODEL_COUNTS="$(state_count "$MODEL_LOG")"
if [ "$MODEL_EXIT" -ne 0 ] || ! grep -q "Model checking completed. No error has been found." "$MODEL_LOG"; then
  fail_check "primary model failed (exit $MODEL_EXIT); see $MODEL_LOG"
  record_result "model" "$TIER" "failed" "$MODEL_EXIT" "$(tail -n 20 "$MODEL_LOG" | tr '\n' ' ')"
else
  echo "model passed: $MODEL_COUNTS"
  record_result "model" "$TIER" "passed" "0" "$MODEL_COUNTS"
fi

REQUIRED_COVERS=(
  CoverDiamondCompletes
  CoverIndependentKeyOrder
  CoverImportCycle
  CoverReexportCycle
  CoverInitSelfCycle
  CoverPanicMidDag
  CoverConstOnlyNoDynamic
  CoverInitOnlyCoordinator
  CoverFallbackLet
  CoverInvalidNamedBlocksFallback
)
VARIANT_COVERS=(
  CoverFallbackMut
  CoverConstFallback
  CoverBaselineFallback
)
ALL_COVERS=("${REQUIRED_COVERS[@]}" "${VARIANT_COVERS[@]}")

echo "== Anti-vacuity covers: 10 required + 3 fallback variants =="
for cover in "${ALL_COVERS[@]}"; do
  NOT_COVER="Not$cover"
  COVER_CONFIG="$WORK_DIR/$NOT_COVER.cfg"
  COVER_LOG="$LOG_DIR/$NOT_COVER.log"
  cat > "$COVER_CONFIG" <<EOF
SPECIFICATION Spec

CONSTANTS
    ModuleBound = $MODULE_BOUND
    ActionBound = $ACTION_BOUND
    DepthBound = $DEPTH_BOUND
    Fault = "none"

INVARIANT $NOT_COVER

CHECK_DEADLOCK TRUE
EOF
  COVER_EXIT=0
  run_tlc "ModuleInitialization.tla" "$(basename "$COVER_CONFIG")" "$COVER_LOG" || COVER_EXIT=$?
  if [ "$COVER_EXIT" -ne 0 ] && grep -Fq "Invariant $NOT_COVER is violated" "$COVER_LOG"; then
    COVER_HITS=$((COVER_HITS + 1))
    record_result "cover" "$cover" "hit" "$COVER_EXIT" "counterexample reaches cover"
    echo "cover hit: $cover"
  else
    fail_check "cover $cover was not reached by TLC (exit $COVER_EXIT)"
    record_result "cover" "$cover" "missing" "$COVER_EXIT" "$(tail -n 12 "$COVER_LOG" | tr '\n' ' ')"
  fi
done

echo "== Protocol mutations: 6 required =="
MUTATION_FILES=()
while IFS= read -r mutation_path; do
  MUTATION_FILES+=("$mutation_path")
done < <(find "$MUTATION_DIR" -maxdepth 1 -type f -name '*.tla' | sort)
if [ "${#MUTATION_FILES[@]}" -ne 6 ]; then
  fail_check "expected 6 protocol mutation files, found ${#MUTATION_FILES[@]}"
fi

targeted_invariant_for_mutation() {
  local mutation_name="$1"
  case "$mutation_name" in
    dependency-direction) echo "DependencyOrder" ;;
    removed-cycle-gate) echo "ImportCycleRejected" ;;
    panic-continues) echo "PanicActionNeverCompletes" ;;
    duplicate-coordinator-call) echo "ModuleCallAtMostOnce" ;;
    invalid-entry-uses-fallback) echo "InvalidNamedBlocksFallback" ;;
    fallback-reinit) echo "FallbackInitializerNotRepeated" ;;
    *) return 1 ;;
  esac
}

SAFETY_CONJUNCTS="$(python3 -I - "$SPEC_DIR/ModuleInitializationCore.tla" <<'PY'
import re
import sys
from pathlib import Path

path = Path(sys.argv[1])
lines = path.read_text(encoding="utf-8").splitlines()
start = None
for index, line in enumerate(lines):
    if line.strip() == "Safety ==":
        start = index + 1
        break
if start is None:
    raise SystemExit(f"fail-closed: Safety operator not found in {path}")
names = []
for offset, line in enumerate(lines[start:]):
    if not line.strip():
        break
    if offset == 0:
        match = re.fullmatch(r"\s*([A-Za-z_][A-Za-z0-9_]*)\s*", line)
    else:
        match = re.fullmatch(r"\s*/\\\s*([A-Za-z_][A-Za-z0-9_]*)\s*", line)
    if not match:
        raise SystemExit(
            f"fail-closed: unexpected line in Safety definition: {line!r}"
        )
    names.append(match.group(1))
if not names:
    raise SystemExit(f"fail-closed: Safety operator has no conjuncts in {path}")
print("\n".join(names))
PY
)" || {
  echo "fail-closed: cannot parse Safety conjuncts from ModuleInitializationCore.tla" >&2
  exit 66
}

for mutation_path in "${MUTATION_FILES[@]}"; do
  mutation_name="$(basename "$mutation_path" .tla)"
  EXPECTED_INVARIANT="$(targeted_invariant_for_mutation "$mutation_name")" || {
    fail_check "unknown protocol mutation without targeted safety invariant: $mutation_name"
    record_result "protocol-mutation" "$mutation_name" "invalid" "67" "unmapped protocol mutation"
    continue
  }
  if ! printf '%s\n' "$SAFETY_CONJUNCTS" | grep -Fxq "$EXPECTED_INVARIANT"; then
    fail_check "targeted invariant $EXPECTED_INVARIANT is not a conjunct of Safety for $mutation_name"
    record_result "protocol-mutation" "$mutation_name" "invalid" "67" "targeted invariant not in Safety"
    continue
  fi
  module_name="$(awk '/^---- MODULE / { sub(/^---- MODULE /, ""); sub(/ ----$/, ""); print; exit }' "$mutation_path")"
  if [ -z "$module_name" ]; then
    fail_check "cannot read TLA+ module name from $mutation_path"
    record_result "protocol-mutation" "$mutation_name" "invalid" "67" "missing module header"
    continue
  fi
  cp "$mutation_path" "$WORK_DIR/$module_name.tla" \
    || { echo "fail-closed: cannot copy mutation module to $WORK_DIR" >&2; exit 67; }
  MUTATION_CONFIG="$WORK_DIR/$mutation_name.cfg"
  MUTATION_LOG="$LOG_DIR/mutation-$mutation_name.log"
  cat > "$MUTATION_CONFIG" <<EOF
SPECIFICATION Spec

CONSTANTS
    ModuleBound = $MODULE_BOUND
    ActionBound = $ACTION_BOUND
    DepthBound = $DEPTH_BOUND
    Fault = "$mutation_name"

INVARIANT $EXPECTED_INVARIANT

CHECK_DEADLOCK TRUE
EOF
  MUTATION_EXIT=0
  run_tlc "$module_name.tla" "$mutation_name.cfg" "$MUTATION_LOG" || MUTATION_EXIT=$?
  if [ "$MUTATION_EXIT" -ne 0 ] && grep -Fq "Invariant $EXPECTED_INVARIANT is violated" "$MUTATION_LOG"; then
    PROTOCOL_MUTANTS_KILLED=$((PROTOCOL_MUTANTS_KILLED + 1))
    record_result "protocol-mutation" "$mutation_name" "killed" "$MUTATION_EXIT" "$EXPECTED_INVARIANT violation"
    echo "mutation killed: $mutation_name ($EXPECTED_INVARIANT)"
  else
    fail_check "protocol mutation survived or failed for an unrelated reason: $mutation_name (exit $MUTATION_EXIT, expected $EXPECTED_INVARIANT violation)"
    record_result "protocol-mutation" "$mutation_name" "survived" "$MUTATION_EXIT" "$(tail -n 12 "$MUTATION_LOG" | tr '\n' ' ')"
  fi
done

echo "== Trace generator self-test =="
SELF_TEST_LOG="$LOG_DIR/trace-generator-self-test.log"
SELF_TEST_EXIT=0
python3 -I "$TRACE_GENERATOR" --self-test >"$SELF_TEST_LOG" 2>&1 || SELF_TEST_EXIT=$?
if [ "$SELF_TEST_EXIT" -eq 0 ]; then
  record_result "trace-generator" "self-test" "passed" "0" "valid and negative cases rejected as expected"
  echo "trace generator self-test passed"
else
  fail_check "trace generator self-test failed (exit $SELF_TEST_EXIT); see $SELF_TEST_LOG"
  record_result "trace-generator" "self-test" "failed" "$SELF_TEST_EXIT" "$(tail -n 8 "$SELF_TEST_LOG" | tr '\n' ' ')"
fi

echo "== Golden trace replay: 10 required =="
TRACE_FILES=()
while IFS= read -r trace_path; do
  TRACE_FILES+=("$trace_path")
done < <(find "$TRACE_DIR" -maxdepth 1 -type f -name '*.ndjson' | sort)
if [ "${#TRACE_FILES[@]}" -ne 10 ]; then
  fail_check "expected 10 golden trace files, found ${#TRACE_FILES[@]}"
fi

for trace_path in "${TRACE_FILES[@]}"; do
  trace_name="$(basename "$trace_path" .ndjson)"
  TRACE_LOG="$LOG_DIR/trace-$trace_name.log"
  if ! python3 -I "$TRACE_GENERATOR" --input "$trace_path" --output "$WORK_DIR/GeneratedTrace.tla" >"$LOG_DIR/trace-generator-$trace_name.log" 2>&1; then
    fail_check "trace conversion failed: $trace_name"
    record_result "golden-trace" "$trace_name" "conversion-failed" "68" "$(tail -n 5 "$LOG_DIR/trace-generator-$trace_name.log" | tr '\n' ' ')"
    continue
  fi
  TRACE_EXIT=0
  run_tlc "TraceReplay.tla" "TraceReplay.cfg" "$TRACE_LOG" || TRACE_EXIT=$?
  if [ "$TRACE_EXIT" -eq 0 ] && grep -q "Model checking completed. No error has been found." "$TRACE_LOG"; then
    TRACE_GOLDEN_PASSED=$((TRACE_GOLDEN_PASSED + 1))
    record_result "golden-trace" "$trace_name" "passed" "0" "$(state_count "$TRACE_LOG")"
    echo "trace passed: $trace_name"
  else
    fail_check "golden trace replay failed: $trace_name (exit $TRACE_EXIT)"
    record_result "golden-trace" "$trace_name" "failed" "$TRACE_EXIT" "$(tail -n 12 "$TRACE_LOG" | tr '\n' ' ')"
  fi
done

echo "== Trace mutation negatives: 3 required =="
TRACE_MUTATION_FILES=()
while IFS= read -r trace_path; do
  TRACE_MUTATION_FILES+=("$trace_path")
done < <(find "$TRACE_MUTATION_DIR" -maxdepth 1 -type f -name '*.ndjson' | sort)
if [ "${#TRACE_MUTATION_FILES[@]}" -ne 3 ]; then
  fail_check "expected 3 trace mutation files, found ${#TRACE_MUTATION_FILES[@]}"
fi

for trace_path in "${TRACE_MUTATION_FILES[@]}"; do
  trace_name="$(basename "$trace_path" .ndjson)"
  TRACE_LOG="$LOG_DIR/trace-mutation-$trace_name.log"
  if ! python3 -I "$TRACE_GENERATOR" --input "$trace_path" --output "$WORK_DIR/GeneratedTrace.tla" >"$LOG_DIR/trace-mutation-generator-$trace_name.log" 2>&1; then
    fail_check "trace mutation conversion failed: $trace_name"
    record_result "trace-mutation" "$trace_name" "conversion-failed" "68" ""
    continue
  fi
  TRACE_EXIT=0
  run_tlc "TraceReplay.tla" "TraceReplay.cfg" "$TRACE_LOG" || TRACE_EXIT=$?
  if [ "$TRACE_EXIT" -ne 0 ] && {
    grep -Fq "Deadlock reached." "$TRACE_LOG" \
      || grep -Fq "Invariant TraceAccepted is violated" "$TRACE_LOG"
  }; then
    TRACE_MUTANTS_KILLED=$((TRACE_MUTANTS_KILLED + 1))
    record_result "trace-mutation" "$trace_name" "killed" "$TRACE_EXIT" "TLC rejected invalid trace"
    echo "trace mutation killed: $trace_name"
  else
    fail_check "trace mutation survived or failed for an unrelated reason: $trace_name (exit $TRACE_EXIT)"
    record_result "trace-mutation" "$trace_name" "survived" "$TRACE_EXIT" "$(tail -n 12 "$TRACE_LOG" | tr '\n' ' ')"
  fi
done

RECEIPT_TIER="$OUTPUT_DIR/assurance-run-$TIER.json"
python3 -I - "$RESULTS_TSV" "$RECEIPT_PATH" "$RECEIPT_TIER" "$TIER" \
  "$RELEASE" "$EXPECTED_SHA" "$MODEL_COUNTS" \
  "$COVER_HITS" "$PROTOCOL_MUTANTS_KILLED" "$TRACE_GOLDEN_PASSED" "$TRACE_MUTANTS_KILLED" \
  "$FAILURES" <<'PY' || exit 1
import json
import sys
from pathlib import Path

results_path, receipt, tier_receipt, tier, release, sha, model_counts = sys.argv[1:8]
cover_hits, protocol_killed, golden_passed, trace_killed, failures = map(int, sys.argv[8:13])

rows = []
with open(results_path, "r", encoding="utf-8") as handle:
    for line in handle:
        parts = line.rstrip("\n").split("\t")
        if len(parts) == 5:
            kind, name, status, exit_code, detail = parts
            rows.append({
                "kind": kind,
                "name": name,
                "status": status,
                "exit_code": int(exit_code) if exit_code.lstrip("-").isdigit() else exit_code,
                "detail": detail,
            })

counts = {
    "covers_required": 10,
    "covers_hit": cover_hits,
    "fallback_variant_covers_hit": max(0, cover_hits - 10),
    "protocol_mutations_killed": protocol_killed,
    "golden_traces_passed": golden_passed,
    "trace_mutations_killed": trace_killed,
    "failures": failures,
}
if failures == 0 and all(value in (13, 6, 10, 3) for value in (cover_hits, protocol_killed, golden_passed, trace_killed)):
    status = "passed"
else:
    status = "failed"

count_parts = model_counts.split() if model_counts else []
model_state_counts = {}
if len(count_parts) >= 2:
    model_state_counts = {
        "states_generated": int(count_parts[0]),
        "distinct_states_found": int(count_parts[1]),
    }

document = {
    "status": status,
    "tier": tier,
    "tla-plus-tlc": {
        "name": "tla2tools",
        "release": release,
        "sha256": sha,
        "digest_verified": True,
    },
    "model": model_state_counts,
    "counts": counts,
    "results": rows,
}

for path in (receipt, tier_receipt):
    Path(path).write_text(json.dumps(document, indent=2, sort_keys=True) + "\n", encoding="utf-8")
print(f"receipt written: {receipt}")
PY

if [ ! -f "$RECEIPT_PATH" ] || [ ! -s "$RECEIPT_PATH" ]; then
  echo "fail-closed: run receipt is missing or empty: $RECEIPT_PATH" >&2
  exit 1
fi

if [ "$FAILURES" -ne 0 ] || [ "$COVER_HITS" -ne 13 ] \
  || [ "$PROTOCOL_MUTANTS_KILLED" -ne 6 ] \
  || [ "$TRACE_GOLDEN_PASSED" -ne 10 ] \
  || [ "$TRACE_MUTANTS_KILLED" -ne 3 ]; then
  echo "Layer 4 gate FAILED: failures=$FAILURES covers=$COVER_HITS/13 (10 required + 3 fallback variants) protocol_mutations=$PROTOCOL_MUTANTS_KILLED/6 golden_traces=$TRACE_GOLDEN_PASSED/10 trace_mutations=$TRACE_MUTANTS_KILLED/3" >&2
  exit 1
fi

echo "Layer 4 gate passed for $TIER: 10/10 required covers + 3/3 fallback variants, 6/6 protocol mutations, 10/10 traces, 3/3 trace mutations"
exit 0
