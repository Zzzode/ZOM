#!/usr/bin/env bash
# run_tests.sh - ZOM grammar conformance test driver
#
# Location: tests/conformance/runners/grammar/run_tests.sh
#
# Responsibilities:
#   - Incrementally build ANTLR grammars from docs/spec/.
#   - Generate the Java lexer/parser and compile the local ParseTool helper.
#   - Collect grammar oracles and diagnostic, HIR and AST Inputs together.
#   - Read the matching grammar expectation, run ParseTool, and compare
#     ACCEPT/REJECT verdicts.
#
# Why not grun/TestRig?
#   ANTLR 4.13 TestRig can throw ClassCastException for split lexer/parser
#   grammars. ParseTool.java directly invokes the requested parser rule.
#
# Usage:
#   bash tests/conformance/runners/grammar/run_tests.sh
#   bash run_tests.sh 04-expressions
#   bash run_tests.sh _neg_
#   bash run_tests.sh reservedSyntax
#   bash run_tests.sh --self-test

set -u
set -o pipefail

if [ "${BASH_VERSINFO[0]}" -lt 4 ]; then
  echo "[FATAL] grammar conformance requires bash 4 or newer." >&2
  echo "        Current shell: bash ${BASH_VERSION}" >&2
  exit 1
fi

# ------------------------------------------------------------------
# Path discovery: script directory plus repository root.
# ------------------------------------------------------------------
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
[ -z "$SCRIPT_DIR" ] && SCRIPT_DIR=.

# Find the repository root by walking up until docs/spec exists.
_repo_root="$SCRIPT_DIR"
while [ "$_repo_root" != "/" ] && [ ! -d "$_repo_root/docs/spec" ]; do
  _repo_root="$(dirname "$_repo_root")"
done
if [ ! -d "$_repo_root/docs/spec" ]; then
  echo "[FATAL] cannot locate docs/spec from $SCRIPT_DIR" >&2
  exit 1
fi

REPO_ROOT="$_repo_root"
SPEC_DIR="$REPO_ROOT/docs/spec"
CONFORMANCE_ROOT="$REPO_ROOT/tests/conformance"
CORPUS_ROOT="$CONFORMANCE_ROOT/corpus"
EXPECTATIONS="$CONFORMANCE_ROOT/expectations"
EXPECTATION_ROOT="$EXPECTATIONS/grammar"
# Build directory: CTest passes a build-tree path; direct shell use defaults to
# the repository build area instead of writing generated files into the corpus.
BUILD_DIR="${ZOM_CONFORMANCE_BUILD_DIR:-$REPO_ROOT/build/conformance-grammar}"

if [ -z "${ANTLRJAR:-}" ]; then
  for candidate in \
    /opt/homebrew/opt/antlr/antlr-*-complete.jar \
    /usr/local/opt/antlr/antlr-*-complete.jar \
    /opt/homebrew/Cellar/antlr/*/antlr-*-complete.jar \
    /usr/local/Cellar/antlr/*/antlr-*-complete.jar \
    "$HOME"/.cache/antlr/antlr-*-complete.jar; do
    if [ -f "$candidate" ]; then
      ANTLRJAR="$candidate"
      break
    fi
  done
fi
ANTLRJAR="${ANTLRJAR:-}"

if [ -z "${JAVA_BIN:-}" ]; then
  for candidate in \
    /usr/local/opt/openjdk/bin/java \
    /opt/homebrew/opt/openjdk/bin/java \
    /usr/local/opt/java/bin/java \
    /opt/homebrew/opt/java/bin/java \
    "$(command -v java 2>/dev/null || true)" \
    /usr/bin/java; do
    if [ -n "$candidate" ] && [ -x "$candidate" ]; then
      JAVA_BIN="$candidate"
      break
    fi
  done
fi
JAVA_BIN="${JAVA_BIN:-java}"

if [ -z "${JAVAC_BIN:-}" ]; then
  for candidate in \
    /usr/local/opt/openjdk/bin/javac \
    /opt/homebrew/opt/openjdk/bin/javac \
    /usr/local/opt/java/bin/javac \
    /opt/homebrew/opt/java/bin/javac \
    "$(command -v javac 2>/dev/null || true)" \
    /usr/bin/javac; do
    if [ -n "$candidate" ] && [ -x "$candidate" ]; then
      JAVAC_BIN="$candidate"
      break
    fi
  done
fi
JAVAC_BIN="${JAVAC_BIN:-javac}"

PATTERN="${1:-}"

if [ -z "$ANTLRJAR" ] || [ ! -f "$ANTLRJAR" ]; then
  echo "[FATAL] ANTLR jar not found." >&2
  echo "        Set ANTLRJAR to an antlr-*-complete.jar path." >&2
  exit 1
fi

scratch=$(mktemp -d "${TMPDIR:-/tmp}/zom-grammar.XXXXXXXX") || exit 2
trap 'rm -rf "$scratch"' EXIT

# ==================================================================
# Incremental ANTLR generation and javac compilation.
# ==================================================================
need_rebuild=0
if [ ! -d "$BUILD_DIR" ] || [ ! -f "$BUILD_DIR/ZomParser.class" ]; then
  need_rebuild=1
else
  for f in "$SPEC_DIR/ZomLexer.g4" "$SPEC_DIR/ZomParser.g4"; do
    if [ "$f" -nt "$BUILD_DIR/ZomParser.java" ]; then
      need_rebuild=1; break
    fi
  done
fi
if [ "$need_rebuild" = "1" ]; then
  echo "(ANTLR) Rebuilding parser/lexer..."
  rm -rf "$BUILD_DIR" && mkdir -p "$BUILD_DIR" || exit 2
  "$JAVA_BIN" -jar "$ANTLRJAR" -Werror -o "$BUILD_DIR" \
    "$SPEC_DIR/ZomLexer.g4" "$SPEC_DIR/ZomParser.g4" \
    >/dev/null 2>"$scratch/antlr.err"
  rc=$?
  if [ $rc != 0 ] || [ ! -f "$BUILD_DIR/ZomParser.java" ]; then
    echo "[FATAL] antlr4 generation failed (exit $rc)" >&2
    cat "$scratch/antlr.err" >&2
    exit 1
  fi
  "$JAVAC_BIN" -cp "$ANTLRJAR" -d "$BUILD_DIR" "$BUILD_DIR"/*.java \
    >/dev/null 2>"$scratch/javac.err"
  rc=$?
  if [ $rc != 0 ]; then
    echo "[FATAL] javac compilation failed (exit $rc)" >&2
    cat "$scratch/javac.err" >&2
    exit 1
  fi
  nclass=$(/bin/ls -1 "$BUILD_DIR"/*.class 2>/dev/null | wc -l | tr -d ' ')
  echo "(ANTLR) OK: $nclass classes"
fi

# ==================================================================
# Reuse the compiled helper until its embedded source changes.
# ==================================================================
if [ ! -f "$BUILD_DIR/ParseTool.class" ] || [ "${BASH_SOURCE[0]}" -nt "$BUILD_DIR/ParseTool.class" ]; then
  cat > "$BUILD_DIR/ParseTool.java" <<'JEOF'
import org.antlr.v4.runtime.*;
import org.antlr.v4.runtime.misc.ParseCancellationException;
import org.antlr.v4.runtime.tree.ParseTree;
import java.lang.reflect.Method;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Paths;
import java.util.List;
public class ParseTool {
  // Only grammar diagnostics and deliberate grammar cancellations mean rejection.
  static final class Outcome {
    boolean rejected;
    String detail = "";
  }

  static Outcome parseOne(String startRule, String source) {
    Outcome out = new Outcome();
    CharStream in = CharStreams.fromString(source);
    ZomLexer lex = new ZomLexer(in);
    CommonTokenStream ts = new CommonTokenStream(lex);
    ZomParser p = new ZomParser(ts);
    p.removeErrorListeners();
    lex.removeErrorListeners();
    final StringBuilder errBuf = new StringBuilder();
    final int[] errs = {0};
    ANTLRErrorListener lst = new BaseErrorListener() {
      public void syntaxError(Recognizer<?,?> r, Object sym, int l, int c, String msg, RecognitionException e) {
        errs[0]++;
        errBuf.append("(syntax) line ").append(l).append(':').append(c).append(' ').append(msg).append('\n');
      }
    };
    p.addErrorListener(lst);
    lex.addErrorListener(lst);
    try {
      Method m = ZomParser.class.getMethod(startRule);
      Object tree = m.invoke(p);
      out.rejected = (p.getNumberOfSyntaxErrors() > 0 || errs[0] > 0);
      if (out.rejected) out.detail = errBuf.toString().trim();
      if (!out.rejected && Boolean.getBoolean("zom.parse.tree"))
        System.out.println(((ParseTree)tree).toStringTree(p));
    } catch (ReflectiveOperationException roe) {
      Throwable cause = roe.getCause();
      if (!(cause instanceof ParseCancellationException)) throw new IllegalStateException(roe);
      out.rejected = true;
      if (errs[0] > 0) out.detail = errBuf.toString().trim() + " | ";
      out.detail += cause.getClass().getSimpleName() + ": " + cause.getMessage();
    }
    return out;
  }

  static String flatten(String text) {
    String s = text.replace('\r', ' ').replace('\n', ' ').replace('\t', ' ').trim();
    return s.length() > 300 ? s.substring(0, 300) : s;
  }

  public static void main(String[] args) throws Exception {
    if (args.length >= 2 && "--batch".equals(args[0])) {
      // One JVM for the entire selection. The manifest lists one source
      // path per line in traversal order; output is one verdict per line:
      //   A\t<path>          accepted cleanly
      //   R\t<path>\t<why>   rejected
      List<String> paths = Files.readAllLines(Paths.get(args[1]), StandardCharsets.UTF_8);
      StringBuilder sb = new StringBuilder();
      for (String path : paths) {
        if (path.isEmpty()) continue;
        String source = new String(Files.readAllBytes(Paths.get(path)), StandardCharsets.UTF_8);
        Outcome out = parseOne("sourceFile", source);
        sb.setLength(0);
        sb.append(out.rejected ? 'R' : 'A').append('\t').append(path);
        if (out.rejected) sb.append('\t').append(flatten(out.detail));
        System.out.println(sb.toString());
      }
      System.out.flush();
      return;
    }
    String startRule = args.length > 0 ? args[0] : "sourceFile";
    StringBuilder sb = new StringBuilder();
    byte[] buf = new byte[16384]; int n;
    while ((n = System.in.read(buf)) > 0) sb.append(new String(buf, 0, n));
    Outcome out = parseOne(startRule, sb.toString());
    if (out.rejected) {
      System.err.println(out.detail);
      System.exit(out.detail.contains("ParseCancellationException") ? 2 : 1);
    }
  }
}
JEOF
  "$JAVAC_BIN" -cp "$ANTLRJAR:$BUILD_DIR" -d "$BUILD_DIR" "$BUILD_DIR/ParseTool.java" \
    >/dev/null 2>"$scratch/helper.err"
  rc=$?
  if [ $rc != 0 ]; then
    echo "[FATAL] ParseTool.java compilation failed (exit $rc):" >&2
    cat "$scratch/helper.err" >&2
    exit 1
  fi
  echo "(ParseTool) built."
fi
CP="$ANTLRJAR:$BUILD_DIR"

# Collect both fixture families before starting the single batch JVM.
total=0 pass=0 fail=0
declare -A dir_pass dir_fail dir_total
fail_files=()
batch_manifest="$scratch/manifest"
batch_results="$scratch/results"
batch_err="$scratch/batch.err"
batch_paths=()
batch_rels=()
batch_expects=()
batch_rules=()
batch_subdirs=()

add_case() {
  local path="$1" rel="$2" expect="$3" rule="$4" subdir="$5"
  total=$((total+1))
  dir_total[$subdir]=$(( ${dir_total[$subdir]:-0} + 1 ))
  printf '%s\n' "$path" >> "$batch_manifest" || exit 2
  batch_paths+=("$path")
  batch_rels+=("$rel")
  batch_expects+=("$expect")
  batch_rules+=("$rule")
  batch_subdirs+=("$subdir")
}

collect_corpus() {
  local expectation rel path line rule expect
  local field='^(covers_rule|expected):[[:space:]]*"(.*)"[[:space:]]*$'
  find "$EXPECTATION_ROOT" -type f -name '*.yml' -print0 | sort -z > "$scratch/oracles" || exit 2
  while IFS= read -r -d '' expectation; do
    rel="${expectation#$EXPECTATION_ROOT/}"
    rel="${rel%.yml}.zom"
    path="$CORPUS_ROOT/$rel"
    if [ ! -f "$path" ]; then
      echo "[FATAL] missing corpus source for grammar expectation $rel" >&2
      exit 2
    fi
    rule="" expect=""
    while IFS= read -r line || [ -n "$line" ]; do
      if [[ "$line" =~ $field ]]; then
        case "${BASH_REMATCH[1]}" in
          covers_rule) rule="${BASH_REMATCH[2]}" ;;
          expected) expect="${BASH_REMATCH[2]}" ;;
        esac
      fi
    done < "$expectation" || exit 2
    [[ "$path" == *"$PATTERN"* || "$rule" == *"$PATTERN"* ]] || continue
    case "$expect" in
      ACCEPT*) expect=ACCEPT ;;
      REJECT*) expect=REJECT ;;
    esac
    add_case "$path" "$rel" "$expect" "${rule:-(unspecified)}" "${rel%%/*}"
  done < "$scratch/oracles"
}

# A custom FileCheck prefix can carry a syntax assertion, too. Only
# positive directives are evidence, never comments or negative checks.
asserts_syntax_error() {
  local line prefixes=CHECK
  local option="--check-prefix(=|[[:space:]]+)[\"']?([[:alnum:]_-]+)"
  while IFS= read -r line || [ -n "$line" ]; do
    if [[ "$line" =~ ^[[:space:]]*//[[:space:]]*RUN:.*%FileCheck && "$line" =~ $option ]]; then
      prefixes+="|${BASH_REMATCH[2]}"
    fi
  done < "$1" || exit 2
  grep -Eq "^[[:space:]]*// ($prefixes)(-(NEXT|SAME|LITERAL|NEXT-LITERAL))?:.*Error \\[ZOM[12][0-9]{3}\\]" "$1"
}

collect_inputs() {
  local layer="$1" path rel check expect rc
  find "$EXPECTATIONS/$layer" -type f -path '*/Inputs/*.zom' -print0 | sort -z > "$scratch/inputs" || exit 2
  while IFS= read -r -d '' path; do
    [[ "$path" == *"$PATTERN"* ]] || continue
    rel="expectations/${path#$EXPECTATIONS/}"
    check="${path%/Inputs/*}/${path##*/}"
    check="${check%.zom}.check"
    if [ "$layer" = diagnostics ] && [ ! -f "$check" ]; then
      echo "[FATAL] missing paired check for $rel: $check" >&2
      exit 2
    fi
    expect=ACCEPT
    if [ "$layer" != hir ] && [ -f "$check" ]; then
      if asserts_syntax_error "$check"; then
        expect=REJECT
      else
        rc=$?
        [ "$rc" = 1 ] || exit 2
      fi
    fi
    add_case "$path" "$rel" "$expect" sourceFile "$layer"
  done < "$scratch/inputs"
}

if [ "$PATTERN" = --self-test ]; then
  # Exercise the normal discovery, classification and comparison on both copies.
  fixture="$EXPECTATIONS/diagnostics/20-ffi"
  grep -Fq 'Error [ZOM4084]' "$fixture/extern_references.check" || exit 2
  for variant in clean mutated; do
    dest="$scratch/diagnostics/$variant"
    mkdir -p "$dest/Inputs" || exit 2
    cp "$fixture/extern_references.check" "$dest/" || exit 2
    cp "$fixture/Inputs/extern_references.zom" "$dest/Inputs/" || exit 2
  done
  mutated="$scratch/diagnostics/mutated/Inputs/extern_references.zom"
  cat >> "$mutated" <<'EOF' || exit 2

extern "C" { fn named(x: &'r i32); }
EOF
  EXPECTATIONS="$scratch"
  EXPECTATION_ROOT="$scratch/grammar"
  # Include controls for verdict branches with no current local fixtures.
  mkdir -p "$EXPECTATION_ROOT" "$scratch/hir/Inputs" "$scratch/ast/Inputs" || exit 2
  cp "$mutated" "$scratch/diagnostics/clean/Inputs/lexical.zom" || exit 2
  echo '// CHECK-NEXT-LITERAL: Error [ZOM1001]' > "$scratch/diagnostics/clean/lexical.check" || exit 2
  cp "$mutated" "$scratch/ast/Inputs/syntax.zom" || exit 2
  cat > "$scratch/ast/syntax.check" <<'EOF' || exit 2
// RUN: %FileCheck %s --check-prefix=AST
// AST: Error [ZOM2025]
EOF
  clean="$scratch/diagnostics/clean/Inputs/extern_references.zom"
  cp "$clean" "$scratch/ast/Inputs/valid.zom" || exit 2
  cp "$clean" "$scratch/hir/Inputs/valid.zom" || exit 2
  PATTERN=""
fi

collect_corpus
for layer in diagnostics hir ast; do
  collect_inputs "$layer"
done

if [ "$total" = 0 ] && [ -z "$PATTERN" ]; then
  echo "[FATAL] no grammar fixtures discovered" >&2
  exit 2
fi

if [ "$total" -gt 0 ]; then
  "$JAVA_BIN" -Djava.awt.headless=true -cp "$CP" ParseTool \
    --batch "$batch_manifest" > "$batch_results" 2> "$batch_err"
  rc=$?
  if [ $rc != 0 ]; then
    echo "[FATAL] batched ParseTool failed (exit $rc):" >&2
    cat "$batch_err" >&2
    exit 1
  fi

  index=0
  while IFS=$'\t' read -r verdict result_path detail; do
    if [ "$index" -ge "$total" ]; then
      echo "[FATAL] batch verdict row $index has no matching expectation" >&2
      exit 2
    fi
    if [[ "$result_path" != "${batch_paths[$index]}" || ( "$verdict" != A && "$verdict" != R ) ||
          ( "$verdict" = A && -n "$detail" ) || ( "$verdict" = R && -z "$detail" ) ]]; then
      echo "[FATAL] invalid batch verdict row $index for ${batch_paths[$index]}: $verdict $result_path" >&2
      exit 2
    fi
    rel="${batch_rels[$index]}"
    expect="${batch_expects[$index]}"
    rule="${batch_rules[$index]}"
    subdir="${batch_subdirs[$index]}"

    status=""
    case "$expect" in
      ACCEPT)
        if [ "$verdict" = "A" ]; then
          status="PASS"
          pass=$((pass+1)); dir_pass[$subdir]=$(( ${dir_pass[$subdir]:-0} + 1 ))
        else
          status="FAIL (rejected)"
          rejected_path="$result_path"
          fail=$((fail+1)); dir_fail[$subdir]=$(( ${dir_fail[$subdir]:-0} + 1 ))
          fail_files+=("$rel  [rejected: ${detail}]")
        fi
        ;;
      REJECT)
        if [ "$verdict" = "R" ]; then
          status="PASS (rejected)"
          pass=$((pass+1)); dir_pass[$subdir]=$(( ${dir_pass[$subdir]:-0} + 1 ))
        else
          status="FAIL [parser ACCEPTED this REJECT test]"
          fail=$((fail+1)); dir_fail[$subdir]=$(( ${dir_fail[$subdir]:-0} + 1 ))
          fail_files+=("$rel  [parser wrongly accepted]")
        fi
        ;;
      *)
        status="FAIL [bad expected verdict (${expect:-empty})]"
        fail=$((fail+1))
        fail_files+=("$rel  [bad expectation metadata]")
        ;;
    esac

    printf '%-60s  %s\n' "$status" "[$rel  rule=${rule}]"
    index=$((index+1))
  done < "$batch_results"

  if [ "$index" != "$total" ]; then
    echo "[FATAL] batch returned $index verdicts for $total expectations" >&2
    exit 2
  fi
fi
if [ "${1:-}" = --self-test ]; then
  if [[ "$total" = 6 && "$pass" = 5 && "$fail" = 1 &&
        "${rejected_path:-}" = "$mutated" ]]; then
    echo "Grammar self-test passed: clean ZOM4084 accepted, mutated input failed as expected."
    exit 0
  fi
  echo "[FATAL] expected only the mutated ZOM4084 input to fail by rejection" >&2
  exit 1
fi

# ==================================================================
# Summary. Directory pass/fail counters are visible because the loop ran in
# this shell.
# ==================================================================
echo
echo "=============================================================="
echo "  Subtotals per directory"
echo "=============================================================="
all_dirs=()
while IFS= read -r d; do
  [ -z "$d" ] && continue
  all_dirs+=("$d")
done < <(cd "$EXPECTATION_ROOT" && /bin/ls -d */ 2>/dev/null | sed 's|/$||' | sort)

for d in "${all_dirs[@]}" diagnostics hir ast; do
  t=${dir_total[$d]:-0}
  p=${dir_pass[$d]:-0}
  f=${dir_fail[$d]:-0}
  pct="0.0"
  if [ "$t" -gt 0 ]; then
    pct=$(awk -v a="$p" -v b="$t" 'BEGIN {printf "%.1f", a*100/b}')
  fi
  printf '  %-18s %3d/%3d passed   (fail %3d)   %5s%%\n' "$d" "$p" "$t" "$f" "$pct"
done

echo
echo "=============================================================="
echo "  TOTAL: $pass/$total passed, $fail failed"
echo "=============================================================="

# ==================================================================
# Declared parser-rule coverage
# ==================================================================
all_rules_file="$scratch/all-rules"
covered_rules_file="$scratch/covered-rules"

awk '
  # Skip comment lines.
  /^[[:space:]]*\/\// { next }
  /^[a-zA-Z][a-zA-Z0-9_]*[[:space:]]*:/ {
    sub(":.*", "", $1)
    if ($1 ~ /^[a-z]/) print $1
    next
  }
  /^[a-zA-Z][a-zA-Z0-9_]*[[:space:]]*$/ {
    name=$1
    getline
    if ($0 ~ /^[[:space:]]*:/ && name ~ /^[a-z]/) print name
  }
' "$SPEC_DIR/ZomParser.g4" 2>/dev/null | grep -v "^$" | sort -u > "$all_rules_file"

# covers_rule is human-readable metadata and may name several productions.
# Tokenize it, then intersect with actual parser rule names so prose and lexer
# symbols cannot inflate this count above 100 percent.
grep -rh "^covers_rule:" "$EXPECTATION_ROOT" 2>/dev/null \
  | sed -nE 's|^covers_rule:[[:space:]]*"(.*)"[[:space:]]*$|\1|p' \
  | tr -cs '[:alnum:]_' '\n' \
  | sort -u \
  | comm -12 "$all_rules_file" - > "$covered_rules_file"

covered=$(wc -l < "$covered_rules_file" | tr -d ' ')
total_rules=$(wc -l < "$all_rules_file" | tr -d ' ')

pct="0.0"
if [ "$total_rules" -gt 0 ]; then
  pct=$(awk -v a="$covered" -v b="$total_rules" 'BEGIN {printf "%.1f", a*100/b}')
fi
echo
echo "Declared parser-rule coverage: $covered/$total_rules rules named by fixture metadata (${pct}%)"

if [ "$covered" -lt "$total_rules" ] 2>/dev/null; then
  missing=$(comm -23 "$all_rules_file" "$covered_rules_file" | wc -l | tr -d ' ')
  if [ "$missing" -gt 0 ] 2>/dev/null; then
    echo "--- Parser rules not named by covers_rule metadata ($missing) ---"
    comm -23 "$all_rules_file" "$covered_rules_file" | awk '{printf "  [ ] %s\n", $0}'
  fi
fi

# ==================================================================
# Failure list and exit status.
# ==================================================================
if [ $fail -gt 0 ]; then
  echo
  echo "=============================================================="
  echo "  FAILURES ($fail):"
  echo "=============================================================="
  for ff in "${fail_files[@]}"; do echo "    x $ff"; done
  exit 1
fi
echo "ALL PASSED."
exit 0
