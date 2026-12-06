#!/usr/bin/env python3

import argparse
import re
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
DIAGNOSTIC_ROOT = ROOT / "compiler/diagnostics"
PRODUCTION_ROOTS = (
    ROOT / "compiler",
    ROOT / "tools",
)
TEST_ROOT = ROOT / "tests"
DEFINITION_PATTERN = re.compile(r"DIAG\(\s*(\d+)\s*,\s*([A-Za-z][A-Za-z0-9_]*)")
REFERENCE = (
    r"(?:\w+::)*(?:DiagID|\w+SourceDiagnostic|Checker(?:Error|Warning|Note)Id|"
    r"Binder(?:Error|Note)Id)::([A-Z]\w*)"
)
REFERENCE_PATTERN = re.compile(r"\b" + REFERENCE)
CODE_PATTERN = re.compile(r"ZOM(\d{4})")
CPP_NON_CODE = re.compile(
    r'R"(?P<delimiter>[^\s()\\]{0,16})\(.*?\)(?P=delimiter)"'
    r'|//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|(?<!\w)\'(?:\\.|[^\'\\\n])*\''
    r"|^\s*\#(?:[^\\\n]|\\[^\n]|\\\n)*",
    re.DOTALL | re.MULTILINE,
)

# Only calls that emit or construct a diagnostic fact count as production
# uses. These APIs are the source, checker, binder, ownership, and IR entry
# points for producing a diagnostic. Registries and validators use other APIs.
TEMPLATE_EMISSION = re.compile(
    r"\b(?:diagnosticEngine\s*\.\s*(?:report|addNote)|errorAt|error)\s*<\s*"
    + REFERENCE + r"\s*>\s*\("
)
FACT_EMISSION = re.compile(
    r"\b(?:DiagnosticFact::from|DiagnosticSecondary::(?:note|previousDeclaration)|"
    r"projectSemanticDiagnosticFact|identifierLookupFact|"
    r"projectWithCauses|projectWithoutCauses|"
    r"SignatureSourceFailureRef|signatureSourceFailure|emitDynFailure|recordSourceFailure|"
    r"CheckerFailureRef|CheckerNoteRef|makeFailure|rejectAggregateLiteralField|"
    r"CoherenceFailureRef|ordinaryFailure|StableDefinitionRedeclaration)"
    r"\s*(?:\w+\s*(?=\{))?([({])"
)

# These helpers select a code for a fact from a typed failure. Only return
# values of helpers actually used by a fact constructor are considered.
SELECTOR_DEFINITION = re.compile(
    r"\b(?:DiagID|CheckerNoteId|BinderErrorId>)\s+"
    r"(\w+)\([^;{}]*\)\s*(?:noexcept\s*)?\{"
)
ASSIGNMENT = re.compile(r"\b(\w+)\s*=(?!=)\s*([^;{}]+);")
MAYBE_BINDING = re.compile(r"\bZC_IF_SOME\(\s*(\w+)\s*,\s*(\w+)\s*\)")
DELIMITER = re.compile(r"[(){}]")
INACTIVE_REFERENCE = re.compile(
    r"\bcase\s+" + REFERENCE + r"|(?:==|!=)\s*" + REFERENCE
    + r"|" + REFERENCE + r"(?:\s*\(\s*\))?\s*(?:==|!=)"
)


@dataclass(frozen=True)
class Definition:
    code: int
    path: Path


def listed_files(root: Path, patterns: tuple[str, ...]):
    suffixes = {pattern.removeprefix("*") for pattern in patterns}
    relative_root = root.relative_to(ROOT)
    result = subprocess.run(
        (
            "git",
            "-C",
            str(ROOT),
            "ls-files",
            "--cached",
            "--others",
            "--exclude-standard",
            "--",
            str(relative_root),
        ),
        check=True,
        capture_output=True,
        text=True,
    )
    files = (ROOT / line for line in result.stdout.splitlines())
    return sorted(path for path in files if path.suffix in suffixes and path.is_file())


def source_files(root: Path):
    return listed_files(root, ("*.cc", "*.h", "*.def", "*.inc"))


def load_definitions() -> dict[str, Definition]:
    definitions: dict[str, Definition] = {}
    codes: dict[int, str] = {}
    for path in sorted(DIAGNOSTIC_ROOT.glob("defs/diagnostics-*.def")):
        for code_text, name in DEFINITION_PATTERN.findall(path.read_text()):
            code = int(code_text)
            if name in definitions:
                raise ValueError(f"duplicate diagnostic name {name}")
            if code in codes:
                raise ValueError(f"duplicate diagnostic code ZOM{code:04d}: {codes[code]} and {name}")
            definitions[name] = Definition(code, path.relative_to(ROOT))
            codes[code] = name
    return definitions


def closing_delimiter(text: str, start: int) -> int:
    depth = 1
    for match in DELIMITER.finditer(text, start):
        depth += 1 if match[0] in "({" else -1
        if depth == 0:
            return match.start()
    return len(text)


def production_references(text: str) -> set[str]:
    code = CPP_NON_CODE.sub(" ", text)
    code = INACTIVE_REFERENCE.sub(" ", code)
    emitted = set(TEMPLATE_EMISSION.findall(code))

    # Walk brace scopes so a same-named local in an unrelated function cannot
    # lend an emission to a validation-only reference. A fact constructor can
    # consume a local code selected by an enclosing or nested statement.
    scopes = []
    stack = []
    for match in re.finditer(r"[{}]", code):
        if match[0] == "{":
            stack.append(match.start())
        elif stack:
            scopes.append((stack.pop(), match.start()))

    def scope_at(position: int) -> tuple[int, int]:
        return next(
            ((start, end) for start, end in scopes if start < position < end),
            (0, len(code)),
        )

    selections = []
    for match in ASSIGNMENT.finditer(code):
        expression = match[2]
        if REFERENCE_PATTERN.search(expression) or re.match(r"\w+\(", expression):
            selections.append((match.start(), match[1], expression, *scope_at(match.start())))
    for match in MAYBE_BINDING.finditer(code):
        selections.append((match.start(), match[1], match[2], *scope_at(match.start())))

    selectors = {
        match[1]: code[match.end():closing_delimiter(code, match.end())]
        for match in SELECTOR_DEFINITION.finditer(code)
    }
    selections.sort(reverse=True)
    for match in FACT_EMISSION.finditer(code):
        position = match.start()
        start, end = scope_at(position)
        arguments = code[match.end():closing_delimiter(code, match.end())]
        # Process local selections backwards so an unwrap or alias can expose
        # its source expression. Include only values read by this fact.
        bindings = {name: (start, end) for name in re.findall(r"\b\w+\b", arguments)}
        values = [arguments]
        for offset, name, expression, selection_start, selection_end in selections:
            if offset >= position or name not in bindings:
                continue
            read_start, read_end = bindings[name]
            if (
                selection_start <= read_start <= selection_end
                or read_start <= selection_start <= read_end
            ):
                values.append(expression)
                for dependency in re.findall(r"\b\w+\b", expression):
                    bindings.setdefault(dependency, (selection_start, selection_end))
        for expression in values:
            emitted.update(REFERENCE_PATTERN.findall(expression))
            for selector in re.findall(r"\b(\w+)\s*\(", expression):
                for value in re.findall(r"\breturn\s+([^;]+);", selectors.get(selector, "")):
                    emitted.update(REFERENCE_PATTERN.findall(value))
    return emitted


def load_emitted() -> set[str]:
    emitted: set[str] = set()
    for root in PRODUCTION_ROOTS:
        for path in source_files(root):
            text = path.read_text(errors="ignore")
            if REFERENCE_PATTERN.search(text):
                emitted.update(production_references(text))
    return emitted


def load_asserted(definitions: dict[str, Definition]) -> set[str]:
    asserted: set[str] = set()
    asserted_codes: set[int] = set()
    for path in source_files(TEST_ROOT):
        text = path.read_text(errors="ignore")
        asserted.update(REFERENCE_PATTERN.findall(text))
        asserted_codes.update(int(code) for code in CODE_PATTERN.findall(text))
    for path in listed_files(TEST_ROOT, ("*.check", "*.zom", "*.yml", "*.md")):
        text = path.read_text(errors="ignore")
        asserted.update(REFERENCE_PATTERN.findall(text))
        asserted_codes.update(int(code) for code in CODE_PATTERN.findall(text))
    asserted.update(name for name, value in definitions.items() if value.code in asserted_codes)
    return asserted


def analyze(
    definitions: dict[str, Definition],
    emitted: set[str],
    asserted: set[str],
) -> list[str]:
    errors: list[str] = []
    defined_names = set(definitions)
    for name in sorted(emitted - defined_names):
        errors.append(f"production references undefined diagnostic {name}")
    for name in sorted(defined_names - emitted):
        value = definitions[name]
        errors.append(f"ZOM{value.code:04d} {name} has no production emission ({value.path})")
    for name in sorted((emitted & defined_names) - asserted):
        value = definitions[name]
        errors.append(f"ZOM{value.code:04d} {name} is emitted but never asserted by a test")
    return errors


def load_baseline():
    definitions = load_definitions()
    return definitions, load_emitted(), load_asserted(definitions)


def run_check() -> int:
    try:
        baseline = load_baseline()
    except (OSError, ValueError, KeyError) as error:
        print(f"diagnostic coverage input error: {error}", file=sys.stderr)
        return 1
    errors = analyze(*baseline)
    if errors:
        print("diagnostic coverage check failed:", file=sys.stderr)
        for error in errors:
            print(f"  - {error}", file=sys.stderr)
        return 1
    definitions, _, _ = baseline
    print(f"diagnostic coverage check passed ({len(definitions)} defined and emitted).")
    return 0


def run_self_test() -> int:
    try:
        definitions, emitted, asserted = load_baseline()
    except (OSError, ValueError, KeyError) as error:
        print(f"diagnostic coverage input error: {error}", file=sys.stderr)
        return 1
    baseline_errors = analyze(definitions, emitted, asserted)
    if baseline_errors:
        print("diagnostic coverage self-test baseline failed:", file=sys.stderr)
        for error in baseline_errors:
            print(f"  - {error}", file=sys.stderr)
        return 1

    failures: list[str] = []

    cli_source = ROOT / "tools/zomc/zomc.cc"
    if not any(cli_source in source_files(root) for root in PRODUCTION_ROOTS):
        failures.append("toolchain CLI is missing from the production source inventory")

    injected = dict(definitions)
    injected["InjectedDeadDiagnostic"] = Definition(9999, Path("injected.def"))
    routing_only = """
#define ROUTE(Name) case DiagID::Name: return CheckerErrorId::Name();
enum class SignatureSourceDiagnostic { InjectedDeadDiagnostic };
static constexpr auto registry[] = {DiagID::InjectedDeadDiagnostic};
// diagnosticEngine.report<DiagID::InjectedDeadDiagnostic>();
const auto sample = R"example(error<DiagID::InjectedDeadDiagnostic>();)example";
bool validate(DiagID code) {
    switch (code) {
        case DiagID::InjectedDeadDiagnostic: return true;
        default: return code == DiagID::InjectedDeadDiagnostic;
    }
}
DiagID unusedSelector(bool value) {
    return DiagID::InjectedDeadDiagnostic;
}
"""
    if not any("InjectedDeadDiagnostic has no production emission" in error for error in analyze(
        injected, emitted | production_references(routing_only), asserted
    )):
        failures.append("routing-only diagnostic mutation was accepted")

    emit = production_references("diagnosticEngine.report<DiagID::InjectedEmission>(where);")
    if not any("undefined diagnostic InjectedEmission" in error for error in analyze(
        definitions, emitted | emit, asserted
    )):
        failures.append("undefined emission mutation was accepted")

    asserted_removed = set(asserted)
    asserted_target = next(iter(sorted(emitted & set(definitions))))
    asserted_removed.discard(asserted_target)
    if asserted_target not in asserted:
        failures.append("baseline has no asserted emission for mutation")
    elif not any("never asserted by a test" in error for error in analyze(
        definitions, emitted, asserted_removed
    )):
        failures.append("untested emission mutation was accepted")

    staged = """
DiagID select(Reason reason) {
    switch (reason) {
        case Reason::First: return DiagID::SelectedEmission;
        case Reason::Other: return DiagID::AlternativeEmission;
    }
}
void project(Reason reason) {
    auto code = select(reason);
    if (reason == Reason::Other) {
        code = DiagID::OverriddenEmission;
    }
    const auto fact = DiagnosticFact::from(occurrence, code, arguments, primary, related);
}
bool verify(DiagID other) {
    auto code = DiagID::UnrelatedLocal;
    return code == other;
}
"""
    if production_references(staged) != {
        "SelectedEmission", "AlternativeEmission", "OverriddenEmission"
    }:
        failures.append("staged producer detection failed")

    if failures:
        print("diagnostic coverage self-test failed:", file=sys.stderr)
        for failure in failures:
            print(f"  - {failure}", file=sys.stderr)
        return 1
    print("diagnostic coverage inventory and producer fixtures passed (5/5).")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser()
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--check", action="store_true")
    mode.add_argument("--self-test", action="store_true")
    args = parser.parse_args()
    return run_check() if args.check else run_self_test()


if __name__ == "__main__":
    raise SystemExit(main())
