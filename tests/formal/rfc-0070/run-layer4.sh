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
LIVE_TRACE=false
ZOMC_PATH=""
while [ "$#" -gt 0 ]; do
  case "$1" in
    --tier0) TIER="tier0"; shift ;;
    --tier1) TIER="tier1"; shift ;;
    --live-trace) LIVE_TRACE=true; shift ;;
    --zomc)
      if [ "$#" -lt 2 ]; then
        echo "usage: $0 --tier0|--tier1 [--zomc <zomc>] | --live-trace <zomc>" >&2
        exit 64
      fi
      ZOMC_PATH="$2"
      LIVE_TRACE=true
      shift 2
      ;;
    --zomc=*)
      ZOMC_PATH="${1#*=}"
      LIVE_TRACE=true
      shift
      ;;
    *)
      if [ "$LIVE_TRACE" = true ] && [ -z "$ZOMC_PATH" ]; then
        ZOMC_PATH="$1"
        shift
      else
        echo "usage: $0 --tier0|--tier1 [--zomc <zomc>] | --live-trace <zomc>" >&2
        exit 64
      fi
      ;;
  esac
done
if [ -z "$TIER" ]; then
  if [ "$LIVE_TRACE" = true ]; then
    TIER="tier0"
  else
    echo "usage: $0 --tier0|--tier1 [--zomc <zomc>] | --live-trace <zomc>" >&2
    exit 64
  fi
fi
if [ "$LIVE_TRACE" = true ] && [ -z "$ZOMC_PATH" ]; then
  echo "fail-closed: --live-trace requires a built zomc path" >&2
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
LIVE_TRACES_PASSED=0
LIVE_MUTANTS_KILLED=0
LIVE_MUTATION_SURVIVORS=0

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

map_live_trace() {
  local scenario_name="$1"
  local raw_trace="$2"
  local final_trace="$3"
  python3 -I - "$scenario_name" "$raw_trace" "$final_trace" <<'PY'
import json
import re
import sys
from pathlib import Path

scenario, raw_path, final_path = sys.argv[1:4]
SYMBOL = re.compile(r"zom\.module\.init\.[0-9a-f]{64}")
MAPPINGS = {
    "diamond": {
        "call_order": [1, 2, 3, 4],
        "actions": {1: [2, 1], 2: [3], 3: [4, 5], 4: [6]},
        "terminal": "entry",
        "complete_modules": 4,
    },
    "independent": {
        "call_order": [2, 1, 3],
        "actions": {2: [3], 1: [2, 1], 3: [4]},
        "terminal": "entry",
        "complete_modules": 3,
    },
    "init_only": {
        "call_order": [2, 1, 3],
        "actions": {2: [3], 1: [2, 1], 3: [4]},
        "terminal": "coordinator_return",
        "complete_modules": 3,
    },
    "fallback_let": {
        "call_order": [2, 1],
        "actions": {2: [3], 1: [2, 1]},
        "terminal": "fallback",
        "complete_modules": 2,
    },
    "panic_mid_dag": {
        "call_order": [1, 2, 3, 4],
        "actions": {1: [2, 1], 2: [3], 3: [4, 5], 4: [6]},
        "terminal": "panic",
        "complete_modules": 2,
    },
}
if scenario not in MAPPINGS:
    print(f"fail-closed: no live mapping for scenario {scenario}", file=sys.stderr)
    raise SystemExit(1)
mapping = MAPPINGS[scenario]
raw_records = []
for line_number, raw_line in enumerate(
    Path(raw_path).read_text(encoding="utf-8").splitlines(), start=1
):
    if not raw_line.strip():
        continue
    record = json.loads(raw_line)
    if not isinstance(record, dict):
        print(f"fail-closed: raw live record {line_number} is not an object", file=sys.stderr)
        raise SystemExit(1)
    raw_records.append(record)
if not raw_records:
    print(f"fail-closed: raw live trace {raw_path} is empty", file=sys.stderr)
    raise SystemExit(1)

symbol_to_module = {}
module_to_symbol = {}
actions_by_module = {}
completed_modules = set()
next_call_index = 0
terminal_seen = False
mapped = []

for record in raw_records:
    event = record.get("event")
    if not isinstance(event, str) or not event:
        print("fail-closed: raw live record event missing", file=sys.stderr)
        raise SystemExit(1)
    if event == "live:module_call":
        symbol = record.get("symbol")
        if not isinstance(symbol, str) or not SYMBOL.fullmatch(symbol):
            print(f"fail-closed: invalid live initializer symbol {symbol!r}", file=sys.stderr)
            raise SystemExit(1)
        if symbol in symbol_to_module:
            print(f"fail-closed: duplicate module call for {symbol}", file=sys.stderr)
            raise SystemExit(1)
        if next_call_index >= len(mapping["call_order"]):
            print("fail-closed: unexpected extra module call", file=sys.stderr)
            raise SystemExit(1)
        module_id = mapping["call_order"][next_call_index]
        next_call_index += 1
        symbol_to_module[symbol] = module_id
        module_to_symbol[module_id] = symbol
        mapped.append(
            {"event": f"module:call:{module_id}", "module": module_id, "symbol": symbol}
        )
    elif event == "live:module_complete":
        symbol = record.get("symbol")
        module_id = symbol_to_module.get(symbol)
        if module_id is None:
            print("fail-closed: module completion for unstarted symbol", file=sys.stderr)
            raise SystemExit(1)
        if module_id in completed_modules:
            print("fail-closed: module completed twice", file=sys.stderr)
            raise SystemExit(1)
        completed_modules.add(module_id)
        mapped.append({"event": f"module:complete:{module_id}", "module": module_id})
    elif event == "live:action_complete":
        symbol = record.get("symbol")
        source_ordinal = record.get("sourceOrdinal")
        module_id = symbol_to_module.get(symbol)
        if module_id is None:
            print("fail-closed: action completion for unstarted module", file=sys.stderr)
            raise SystemExit(1)
        if module_id in completed_modules:
            print("fail-closed: action completion after module completed", file=sys.stderr)
            raise SystemExit(1)
        if not isinstance(source_ordinal, int) or isinstance(source_ordinal, bool) or source_ordinal < 0:
            print("fail-closed: invalid live action sourceOrdinal", file=sys.stderr)
            raise SystemExit(1)
        seen = actions_by_module.setdefault(module_id, 0)
        expected_actions = mapping["actions"][module_id]
        if seen >= len(expected_actions):
            print("fail-closed: unexpected extra action completion", file=sys.stderr)
            raise SystemExit(1)
        action_id = expected_actions[seen]
        actions_by_module[module_id] = seen + 1
        mapped.append(
            {
                "event": f"action:complete:{action_id}",
                "action": action_id,
                "sourceOrdinal": source_ordinal,
            }
        )
    elif event == "live:entry_call":
        entry = record.get("entry")
        if not isinstance(entry, str) or not entry or entry != "main":
            print(f"fail-closed: unexpected live entry {entry!r}", file=sys.stderr)
            raise SystemExit(1)
        terminal_seen = True
        mapped.append({"event": f"entry:call:{entry}", "entry": entry})
    elif event == "live:fallback_load":
        kind = record.get("kind")
        if kind not in ("let", "mut", "const"):
            print(f"fail-closed: unexpected fallback kind {kind!r}", file=sys.stderr)
            raise SystemExit(1)
        terminal_seen = True
        if kind == "const":
            mapped.append({"event": "fallback:materialize:const"})
        else:
            mapped.append({"event": f"fallback:load:{kind}", "fallback": kind})
    elif event == "live:coordinator_return":
        exit_code = record.get("exitCode")
        if not isinstance(exit_code, int) or isinstance(exit_code, bool):
            print("fail-closed: invalid coordinator return code", file=sys.stderr)
            raise SystemExit(1)
        terminal_seen = True
        mapped.append(
            {"event": f"coordinator:return:{exit_code}", "exitCode": exit_code}
        )
    else:
        print(f"fail-closed: unknown live event {event!r}", file=sys.stderr)
        raise SystemExit(1)

if scenario == "panic_mid_dag":
    if next_call_index != 3 or len(completed_modules) != 2:
        print("fail-closed: panic trace is not an aborted prefix", file=sys.stderr)
        raise SystemExit(1)
    if actions_by_module.get(1) != 2 or actions_by_module.get(2) != 1 or actions_by_module.get(3) != 1:
        print("fail-closed: panic trace action prefix disagrees", file=sys.stderr)
        raise SystemExit(1)
    if terminal_seen or not mapped or mapped[-1].get("action") != 4:
        print("fail-closed: panic trace has a post-panic or terminal event", file=sys.stderr)
        raise SystemExit(1)
else:
    if next_call_index != len(mapping["call_order"]):
        print("fail-closed: live trace is missing module calls", file=sys.stderr)
        raise SystemExit(1)
    if len(completed_modules) != mapping["complete_modules"]:
        print("fail-closed: live trace is missing module completions", file=sys.stderr)
        raise SystemExit(1)
    for module_id, expected_actions in mapping["actions"].items():
        if actions_by_module.get(module_id, 0) != len(expected_actions):
            print("fail-closed: live trace action count disagrees", file=sys.stderr)
            raise SystemExit(1)
    if not terminal_seen:
        print("fail-closed: live trace is missing its terminal event", file=sys.stderr)
        raise SystemExit(1)
    terminal = mapping["terminal"]
    last_event = mapped[-1]["event"]
    if terminal == "entry" and not last_event.startswith("entry:call:"):
        print("fail-closed: live trace does not end with the entry call", file=sys.stderr)
        raise SystemExit(1)
    if terminal == "fallback" and not last_event.startswith("fallback:"):
        print("fail-closed: live trace does not end with a fallback load", file=sys.stderr)
        raise SystemExit(1)
    if terminal == "coordinator_return" and not last_event.startswith("coordinator:return:"):
        print("fail-closed: live trace does not end with a coordinator return", file=sys.stderr)
        raise SystemExit(1)
    if terminal == "fallback" and last_event != "fallback:load:let":
        print("fail-closed: live fallback trace is not a let load", file=sys.stderr)
        raise SystemExit(1)

with Path(final_path).open("a", encoding="utf-8", newline="\n") as handle:
    for record in mapped:
        handle.write(json.dumps(record, separators=(",", ":")) + "\n")
PY
}

run_live_trace_gate() {
  local live_root="$WORK_DIR/live"
  local live_log="$LOG_DIR/live"
  local live_fixtures="$ROOT/tests/formal/rfc-0070/live"
  local init_trace_source="$ROOT/tests/formal/rfc-0070/init-trace.c"
  mkdir -p "$live_root" "$live_log" \
    || { echo "fail-closed: cannot create live trace work directories" >&2; exit 67; }
  if [ ! -x "$ZOMC_PATH" ]; then
    fail_check "live trace zomc path is not executable: $ZOMC_PATH"
    record_result "live-tool" "zomc" "missing" "65" "$ZOMC_PATH"
    return 0
  fi
  local zomc_real
  zomc_real="$(cd "$(dirname "$ZOMC_PATH")" && pwd)/$(basename "$ZOMC_PATH")"
  local runtime_dir=""
  local candidate
  for candidate in \
    "$(dirname "$zomc_real")/../lib/zom/runtime" \
    "$(dirname "$zomc_real")/../runtime"; do
    if [ -f "$candidate/entry.o" ] && [ -f "$candidate/libruntime.a" ]; then
      runtime_dir="$(cd "$candidate" && pwd)"
      break
    fi
  done
  if [ -z "$runtime_dir" ]; then
    fail_check "live trace runtime assets (entry.o, libruntime.a) are missing for $zomc_real"
    record_result "live-tool" "runtime-assets" "missing" "65" "$zomc_real"
    return 0
  fi
  local cc_bin="${CC:-cc}"
  if ! command -v "$cc_bin" >/dev/null 2>&1; then
    fail_check "live trace C compiler is unavailable: $cc_bin"
    record_result "live-tool" "cc" "missing" "65" "$cc_bin"
    return 0
  fi
  local init_obj="$live_root/init_trace.o"
  if ! "$cc_bin" -std=c11 -O0 -fPIC -Wall -Wextra -Werror -c "$init_trace_source" \
      -o "$init_obj" >"$live_log/init-trace-compile.log" 2>&1; then
    fail_check "failed to compile tests/formal/rfc-0070/init-trace.c"
    record_result "live-tool" "init-trace" "failed" "66" "compile failed"
    return 0
  fi

  local scenarios=(
    "diamond|live_diamond|complete|0||run||"
    "independent|live_independent|complete|0||run||"
    "import_cycle|live_import_cycle|import_rejected|-1|ZOM3011|error||"
    "reexport_cycle|live_reexport_cycle|import_rejected|-1|ZOM3014|error||"
    "init_self_cycle|live_init_self_cycle|init_rejected|-1|ZOM4185|error||"
    "panic_mid_dag|live_panic_mid_dag|panic_abort|101||panic|mid2|3"
    "const_only|live_const_only|object_only|-1||object||"
    "init_only|live_init_only|complete|0||run||"
    "fallback_let|live_fallback_let|complete|0||run||"
    "invalid_named|live_invalid_named|entry_blocked|-1||blocked||"
  )
  local scenario_def name package stage expected_exit diagnostic mode fault_mod fault_action
  for scenario_def in "${scenarios[@]}"; do
    IFS='|' read -r name package stage expected_exit diagnostic mode fault_mod fault_action \
      <<<"$scenario_def"
    local scenario_root="$live_root/$name"
    rm -rf "$scenario_root"
    mkdir -p "$scenario_root/objects"
    cp -R "$live_fixtures/$name" "$scenario_root/package" \
      || { fail_check "missing live fixture: $name"; record_result "live-trace" "$name" "fixture-missing" "67" ""; continue; }
    local final_trace="$scenario_root/trace.ndjson"
    local raw_trace="$scenario_root/runtime.raw.ndjson"
    python3 -I - "$final_trace" "$name" "$stage" "$expected_exit" "$diagnostic" <<'PY'
import json
import sys
from pathlib import Path

final_path, scenario, stage, exit_code, diagnostic = sys.argv[1:6]
record = {
    "event": "begin",
    "scenario": scenario,
    "expectedStage": stage,
    "expectedExitCode": int(exit_code),
    "expectedDiagnostic": diagnostic,
}
Path(final_path).write_text(
    json.dumps(record, separators=(",", ":")) + "\n", encoding="ascii"
)
PY
    local compile_log="$live_log/compile-$name.log"
    local output_target="$scenario_root/objects/"
    if [ "$mode" = "object" ]; then
      output_target="$scenario_root/objects/object.o"
    fi
    local compile_exit=0
    if [ -n "$fault_mod" ]; then
      env -u ZOM_TEST_INIT_TRACE_RAW \
        ZOM_TEST_INIT_TRACE="$final_trace" \
        ZOM_TEST_INIT_FAULT_MODULE="$fault_mod" \
        ZOM_TEST_INIT_FAULT_ACTION="$fault_action" \
        "$zomc_real" compile --manifest-path "$scenario_root/package/Zom.toml" \
          --package "$package" --bin "$package" --emit=binary \
          -o "$output_target" >"$compile_log" 2>&1 || compile_exit=$?
    else
      env -u ZOM_TEST_INIT_TRACE_RAW -u ZOM_TEST_INIT_FAULT_MODULE \
        -u ZOM_TEST_INIT_FAULT_ACTION ZOM_TEST_INIT_TRACE="$final_trace" \
        "$zomc_real" compile --manifest-path "$scenario_root/package/Zom.toml" \
          --package "$package" --bin "$package" --emit=binary \
          -o "$output_target" >"$compile_log" 2>&1 || compile_exit=$?
    fi
    local scenario_failed=false
    if [ "$mode" = "error" ]; then
      if [ "$compile_exit" -eq 0 ]; then
        fail_check "live scenario $name unexpectedly compiled"
        scenario_failed=true
      fi
    elif [ "$compile_exit" -ne 0 ]; then
      fail_check "live scenario $name failed to compile (exit $compile_exit); see $compile_log"
      scenario_failed=true
    elif [ "$mode" = "object" ] && [ ! -s "$output_target" ]; then
      fail_check "live scenario $name emitted no object file"
      scenario_failed=true
    fi
    if [ "$mode" = "run" ] || [ "$mode" = "panic" ]; then
      if [ "$scenario_failed" = false ]; then
        local -a object_list=()
        shopt -s nullglob
        object_list=("$scenario_root"/objects/*.o)
        shopt -u nullglob
        if [ "${#object_list[@]}" -eq 0 ]; then
          fail_check "live scenario $name emitted no module objects"
          scenario_failed=true
        elif ! "$cc_bin" -o "$scenario_root/program" "$init_obj" "${object_list[@]}" \
            "$runtime_dir/entry.o" "$runtime_dir/libruntime.a" \
            >"$live_log/link-$name.log" 2>&1; then
          fail_check "live scenario $name failed to link; see $live_log/link-$name.log"
          scenario_failed=true
        else
          local run_exit=0
          env -u ZOM_TEST_INIT_TRACE -u ZOM_TEST_INIT_FAULT_MODULE \
            -u ZOM_TEST_INIT_FAULT_ACTION ZOM_TEST_INIT_TRACE_RAW="$raw_trace" \
            "$scenario_root/program" >"$scenario_root/stdout" 2>"$scenario_root/stderr" \
            || run_exit=$?
          if [ "$mode" = "panic" ]; then
            if [ "$run_exit" -ne 101 ]; then
              fail_check "live panic scenario $name exited $run_exit instead of 101"
              scenario_failed=true
            elif ! python3 -I - "$scenario_root/stderr" <<'PY'
import sys
from pathlib import Path
data = Path(sys.argv[1]).read_bytes()
if data.count(b"\n") != 1 or not data.endswith(b"\n"):
    raise SystemExit("panic stderr is not one line")
line = data.decode("utf-8", errors="strict")
if not line.startswith("zom: panic: ") or "explicit-panic" not in line:
    raise SystemExit("panic stderr does not conform to RFC 0046 framing")
PY
            then
              fail_check "live panic scenario $name stderr does not conform to RFC 0046"
              scenario_failed=true
            elif ! map_live_trace "$name" "$raw_trace" "$final_trace" \
                >"$live_log/map-$name.log" 2>&1; then
              fail_check "live panic trace mapping failed for $name"
              scenario_failed=true
            else
              python3 -I - "$final_trace" <<'PY'
import sys
from pathlib import Path
with Path(sys.argv[1]).open("a", encoding="utf-8", newline="\n") as handle:
    handle.write('{"event":"panic:exit:101","exitCode":101}\n')
PY
            fi
          else
            if [ "$run_exit" -ne "$expected_exit" ]; then
              fail_check "live scenario $name exited $run_exit instead of $expected_exit"
              scenario_failed=true
            elif [ -s "$scenario_root/stderr" ]; then
              fail_check "live scenario $name wrote unexpected stderr"
              scenario_failed=true
            elif ! map_live_trace "$name" "$raw_trace" "$final_trace" \
                >"$live_log/map-$name.log" 2>&1; then
              fail_check "live trace mapping failed for $name"
              scenario_failed=true
            fi
          fi
        fi
      fi
    fi
    if [ "$scenario_failed" = true ]; then
      record_result "live-trace" "$name" "failed" "1" "$(tail -n 6 "$compile_log" | tr '\n' ' ')"
      continue
    fi
    if ! python3 -I "$TRACE_GENERATOR" --input "$final_trace" \
        --output "$WORK_DIR/GeneratedTrace.tla" >"$live_log/convert-$name.log" 2>&1; then
      fail_check "live trace conversion failed: $name"
      record_result "live-trace" "$name" "conversion-failed" "68" "$(tail -n 5 "$live_log/convert-$name.log" | tr '\n' ' ')"
      continue
    fi
    local replay_exit=0
    run_tlc "TraceReplay.tla" "TraceReplay.cfg" "$live_log/replay-$name.log" || replay_exit=$?
    if [ "$replay_exit" -eq 0 ] && grep -q "Model checking completed. No error has been found." "$live_log/replay-$name.log"; then
      LIVE_TRACES_PASSED=$((LIVE_TRACES_PASSED + 1))
      record_result "live-trace" "$name" "passed" "0" "$(state_count "$live_log/replay-$name.log")"
      echo "live trace passed: $name"
    else
      fail_check "live trace replay failed: $name (exit $replay_exit); see $live_log/replay-$name.log"
      record_result "live-trace" "$name" "failed" "$replay_exit" "$(tail -n 12 "$live_log/replay-$name.log" | tr '\n' ' ')"
    fi
  done

  local mutation_dir="$live_log/mutations"
  mkdir -p "$mutation_dir"
  if ! python3 -I - "$live_root" "$mutation_dir" <<'PY'
import json
import sys
from pathlib import Path

live_root = Path(sys.argv[1])
out = Path(sys.argv[2])

def load_trace(path):
    records = []
    for line in path.read_text(encoding="utf-8").splitlines():
        if line.strip():
            records.append(json.loads(line))
    return records

def write_trace(name, records):
    path = out / name
    path.write_text(
        "".join(json.dumps(r, separators=(",", ":")) + "\n" for r in records),
        encoding="ascii",
    )
    if not path.read_text(encoding="utf-8").strip():
        raise SystemExit(f"mutation {name} is empty")

diamond = load_trace(live_root / "diamond" / "trace.ndjson")
panic = load_trace(live_root / "panic_mid_dag" / "trace.ndjson")
fallback = load_trace(live_root / "fallback_let" / "trace.ndjson")

dropped = [r for r in diamond]
drop_index = next(
    (i for i, r in enumerate(dropped) if str(r.get("event", "")).startswith("action:complete:")),
    None,
)
if drop_index is None:
    raise SystemExit("drop-event source has no action event")
del dropped[drop_index]
if len(dropped) != len(diamond) - 1:
    raise SystemExit("drop-event mutation did not drop an event")
write_trace("drop-event.ndjson", dropped)

wrong = [r for r in diamond]
call2 = next((i for i, r in enumerate(wrong) if r.get("event") == "module:call:2"), None)
call3 = next((i for i, r in enumerate(wrong) if r.get("event") == "module:call:3"), None)
if call2 is None or call3 is None or call2 == call3:
    raise SystemExit("wrong-module-order source lacks module calls 2 and 3")
wrong[call2], wrong[call3] = wrong[call3], wrong[call2]
if wrong == diamond:
    raise SystemExit("wrong-module-order mutation is unchanged")
write_trace("wrong-module-order.ndjson", wrong)

after = [r for r in panic]
if not after or after[-1].get("event") != "panic:exit:101":
    raise SystemExit("continue-after-panic source does not end in panic")
after.append({"event": "action:complete:5", "action": 5, "sourceOrdinal": 2})
write_trace("continue-after-panic.ndjson", after)

duplicate = [r for r in diamond]
first_call = next((i for i, r in enumerate(duplicate) if r.get("event") == "module:call:1"), None)
if first_call is None:
    raise SystemExit("duplicate-coordinator-call source lacks module:call:1")
duplicate.insert(first_call + 1, dict(duplicate[first_call]))
write_trace("duplicate-coordinator-call.ndjson", duplicate)

reinit = [r for r in fallback]
if not reinit or not str(reinit[-1].get("event", "")).startswith("fallback:load:"):
    raise SystemExit("fallback-reinit source does not end in a fallback load")
reinit.append({"event": "fallback:load:let", "fallback": "let"})
write_trace("fallback-reinit.ndjson", reinit)
PY
  then
    fail_check "failed to generate live trace mutations"
    record_result "live-trace-mutation" "generator" "failed" "67" ""
  fi
  local live_mutation_files=()
  while IFS= read -r mutation_path; do
    live_mutation_files+=("$mutation_path")
  done < <(find "$mutation_dir" -maxdepth 1 -type f -name '*.ndjson' | sort)
  if [ "${#live_mutation_files[@]}" -ne 5 ]; then
    fail_check "expected 5 live trace mutation files, found ${#live_mutation_files[@]}"
  fi
  local mutation_path mutation_name
  for mutation_path in "${live_mutation_files[@]}"; do
    mutation_name="$(basename "$mutation_path" .ndjson)"
    local mutation_log="$live_log/mutation-$mutation_name.log"
    if ! python3 -I "$TRACE_GENERATOR" --input "$mutation_path" \
        --output "$WORK_DIR/GeneratedTrace.tla" \
        >"$live_log/mutation-convert-$mutation_name.log" 2>&1; then
      fail_check "live trace mutation conversion failed: $mutation_name"
      record_result "live-trace-mutation" "$mutation_name" "conversion-failed" "68" ""
      continue
    fi
    local mutation_exit=0
    run_tlc "TraceReplay.tla" "TraceReplay.cfg" "$mutation_log" || mutation_exit=$?
    if [ "$mutation_exit" -ne 0 ] && {
      grep -Fq "Deadlock reached." "$mutation_log" \
        || grep -Fq "Invariant TraceAccepted is violated" "$mutation_log"; \
    }; then
      LIVE_MUTANTS_KILLED=$((LIVE_MUTANTS_KILLED + 1))
      record_result "live-trace-mutation" "$mutation_name" "killed" "$mutation_exit" "TLC rejected invalid live trace mutation"
      echo "live trace mutation killed: $mutation_name"
    else
      LIVE_MUTATION_SURVIVORS=$((LIVE_MUTATION_SURVIVORS + 1))
      fail_check "live trace mutation survived or failed for an unrelated reason: $mutation_name (exit $mutation_exit)"
      record_result "live-trace-mutation" "$mutation_name" "survived" "$mutation_exit" "$(tail -n 12 "$mutation_log" | tr '\n' ' ')"
    fi
  done
  if [ "$LIVE_TRACES_PASSED" -ne 10 ] || [ "$LIVE_MUTANTS_KILLED" -ne 5 ] \
    || [ "$LIVE_MUTATION_SURVIVORS" -ne 0 ]; then
    fail_check "live trace gate incomplete: traces=$LIVE_TRACES_PASSED/10 mutations=$LIVE_MUTANTS_KILLED/5 survivors=$LIVE_MUTATION_SURVIVORS"
  fi
}

if [ "$LIVE_TRACE" = true ]; then
  echo "== Stage B live implementation trace gate =="
  run_live_trace_gate
fi

RECEIPT_TIER="$OUTPUT_DIR/assurance-run-$TIER.json"
python3 -I - "$RESULTS_TSV" "$RECEIPT_PATH" "$RECEIPT_TIER" "$TIER" \
  "$RELEASE" "$EXPECTED_SHA" "$MODEL_COUNTS" \
  "$COVER_HITS" "$PROTOCOL_MUTANTS_KILLED" "$TRACE_GOLDEN_PASSED" "$TRACE_MUTANTS_KILLED" \
  "$FAILURES" "$LIVE_TRACE" "$LIVE_TRACES_PASSED" "$LIVE_MUTANTS_KILLED" \
  "$LIVE_MUTATION_SURVIVORS" <<'PY' || exit 1
import json
import sys
from pathlib import Path

results_path, receipt, tier_receipt, tier, release, sha, model_counts = sys.argv[1:8]
cover_hits, protocol_killed, golden_passed, trace_killed, failures = map(int, sys.argv[8:13])
live_requested = sys.argv[13] == "true"
live_passed, live_mutants_killed, live_mutation_survivors = map(int, sys.argv[14:17])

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
if live_requested:
    counts["live_traces_passed"] = live_passed
    counts["live_trace_mutations_killed"] = live_mutants_killed
    counts["live_trace_mutation_survivors"] = live_mutation_survivors
base_passed = failures == 0 and all(
    value in (13, 6, 10, 3)
    for value in (cover_hits, protocol_killed, golden_passed, trace_killed)
)
live_passed_ok = (
    not live_requested
    or (
        live_passed == 10
        and live_mutants_killed == 5
        and live_mutation_survivors == 0
    )
)
status = "passed" if base_passed and live_passed_ok else "failed"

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

LIVE_FAILED=false
if [ "$LIVE_TRACE" = true ]; then
  if [ "$LIVE_TRACES_PASSED" -ne 10 ] || [ "$LIVE_MUTANTS_KILLED" -ne 5 ] \
    || [ "$LIVE_MUTATION_SURVIVORS" -ne 0 ]; then
    LIVE_FAILED=true
  fi
fi
if [ "$FAILURES" -ne 0 ] || [ "$COVER_HITS" -ne 13 ] \
  || [ "$PROTOCOL_MUTANTS_KILLED" -ne 6 ] \
  || [ "$TRACE_GOLDEN_PASSED" -ne 10 ] \
  || [ "$TRACE_MUTANTS_KILLED" -ne 3 ] || [ "$LIVE_FAILED" = true ]; then
  echo "Layer 4 gate FAILED: failures=$FAILURES covers=$COVER_HITS/13 (10 required + 3 fallback variants) protocol_mutations=$PROTOCOL_MUTANTS_KILLED/6 golden_traces=$TRACE_GOLDEN_PASSED/10 trace_mutations=$TRACE_MUTANTS_KILLED/3 live_traces=$LIVE_TRACES_PASSED/10 live_trace_mutations=$LIVE_MUTANTS_KILLED/5 live_trace_mutation_survivors=$LIVE_MUTATION_SURVIVORS" >&2
  exit 1
fi

if [ "$LIVE_TRACE" = true ]; then
  echo "Layer 4 gate passed for $TIER: 10/10 required covers + 3/3 fallback variants, 6/6 protocol mutations, 10/10 traces, 3/3 trace mutations, 10/10 live implementation traces, 5/5 live trace mutations"
else
  echo "Layer 4 gate passed for $TIER: 10/10 required covers + 3/3 fallback variants, 6/6 protocol mutations, 10/10 traces, 3/3 trace mutations"
fi
exit 0
