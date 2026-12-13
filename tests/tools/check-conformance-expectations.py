#!/usr/bin/env python3
"""Enforce the diagnostic and artifact lit expectation contracts."""

import argparse
from pathlib import Path
import re
import shlex
import sys
import tempfile


EXPECTATIONS = Path(__file__).resolve().parents[1] / "conformance" / "expectations"
RUN = re.compile(r"^[ \t]*//[ \t]*RUN:[ \t]*(.+)$", re.MULTILINE)
DIAGNOSTIC_NEGATION = re.compile(
    r"^[ \t]*(?://[ \t]*)?[A-Z0-9_-]+-NOT:[^\n]*(?:internal compiler error|error \[)",
    re.IGNORECASE | re.MULTILINE,
)
ARTIFACT_FLAGS = {"--dump-hir", "--dump-mir", "--dump-dispatch"}
TARGET_HEX = ("61617263683634", "6170706c65", "64617277696e", "7838365f3634", "6c696e7578")
MACHINE_PATHS = ("/Users/", "/home/")


def run_commands(content: str):
    """Read the simple shell commands in lit RUN directives."""
    for run in RUN.findall(content):
        words = shlex.shlex(run, posix=True, punctuation_chars=";&|()<>")
        words.whitespace_split = True
        command = []
        for word in [*words, ";"]:
            if word not in {";", "&&", "||", "|", "&", "(", ")"}:
                command.append(word)
                continue
            if command:
                yield command
            command = []


def check_prefix(command: list[str]) -> str:
    prefix = "CHECK"
    for index, word in enumerate(command):
        if word.startswith("--check-prefix="):
            prefix = word.split("=", 1)[1]
        elif word == "--check-prefix" and index + 1 < len(command):
            prefix = command[index + 1]
    return prefix


def compiles_input(command: list[str], expected: str) -> bool:
    """Match the single source operand consumed by run-zomc-package.py."""
    if command[0] == "!":
        command = command[1:]
    if command[:2] != ["%zomc", "compile"]:
        return False
    sources = [
        word for previous, word in zip(command[1:], command[2:])
        if word.endswith(".zom") and not word.startswith("-")
        and previous not in {"--output", "-o"} and ">" not in previous and "<" not in previous
    ]
    return sources == [expected]


def violations(layer: str, content: str, required_input: str) -> list[str]:
    problems = []
    commands = list(run_commands(content))
    compiler = [
        command for command in commands
        if command[0] == "%zomc" or command[:2] == ["!", "%zomc"]
    ]
    if not compiler:
        problems.append("missing a %zomc RUN command")
    elif required_input and not any(compiles_input(command, required_input) for command in compiler):
        problems.append(f"no %zomc compile RUN command uses {required_input} as its source")
    prefixes = {check_prefix(command) for command in commands if command[0] == "%FileCheck"}
    if not prefixes:
        problems.append("missing a %FileCheck RUN command")
    elif "CHECK" not in prefixes:
        problems.append("default CHECK assertions must be used by a %FileCheck RUN command")
    for prefix in sorted(prefixes | {"CHECK"}):
        pattern = rf"^\s*// {re.escape(prefix)}(?:-NEXT|-LITERAL)?:[^\S\n]*\S"
        if not re.search(pattern, content, re.MULTILINE):
            problems.append(f"missing a nonempty positive {prefix} assertion")
    if layer == "diagnostics":
        if any(command[0] != "!" for command in compiler):
            problems.append("diagnostic compiler commands must be negated with !")
        return problems

    for command in compiler:
        if command[0] == "!":
            problems.append("artifact compiler commands must succeed")
        if "--check" in command:
            problems.append("artifact compiler commands cannot use --check")
        if not any(arg in ARTIFACT_FLAGS or (arg.startswith("--emit=") and arg[7:]) for arg in command):
            problems.append("artifact compiler commands must emit an artifact")
    if DIAGNOSTIC_NEGATION.search(content):
        problems.append("artifact expectations cannot use diagnostic CHECK-NOT assertions")
    if any(fragment in content.lower() for fragment in TARGET_HEX):
        problems.append("hardcoded host target triple in hex")
    if any(path in content for path in MACHINE_PATHS):
        problems.append("hardcoded absolute machine path")
    return problems


def check_expectations(root: Path) -> tuple[dict[str, int], list[str]]:
    counts = {}
    problems = []
    for layer in ("diagnostics", "hir"):
        files = sorted((root / layer).rglob("*.check"))
        inputs = {
            source.parent.parent / source.with_suffix(".check").name: source
            for source in (root / layer).rglob("Inputs/*.zom")
        }
        counts[layer] = len(files)
        if not files:
            problems.append(f"{layer}: no .check files found")
        for path in files:
            source = inputs.pop(path, None)
            required_input = f"%S/Inputs/{source.name}" if source else ""
            try:
                errors = violations(layer, path.read_text(encoding="utf-8"), required_input)
            except (ValueError, OSError) as error:
                errors = [str(error)]
            problems.extend(f"{path.relative_to(root)}: {error}" for error in errors)
        for path, source in sorted(inputs.items()):
            problems.append(f"{source.relative_to(root)}: missing paired {path.relative_to(root)}")
    return counts, problems


def self_test() -> None:
    filecheck_run = "// RUN: %FileCheck %s --input-file %t\n"
    diagnostic_run = "// RUN: cd %corpus && ! %zomc compile --check bad.zom > %t 2>&1\n" + filecheck_run
    artifact_run = "// RUN: %zomc compile --dump-hir %corpus/good.zom > %t 2>&1\n" + filecheck_run
    positive = "// CHECK: expected record\n"
    negative_only = "// CHECK-NOT: unexpected artifact record\n"
    with tempfile.TemporaryDirectory(prefix="zom-expectation-hygiene-") as directory:
        root = Path(directory)
        diagnostic = root / "diagnostics" / "diagnostic.check"
        artifact = root / "hir" / "artifact.check"
        for path in (diagnostic, artifact):
            path.parent.mkdir()
        diagnostic.write_text(diagnostic_run + positive, encoding="ascii")
        artifact.write_text(artifact_run + positive, encoding="ascii")
        if problems := check_expectations(root)[1]:
            raise RuntimeError(f"valid fixtures were rejected: {problems}")

        # Each mutation must trigger its own rule while both layers remain present.
        mutations = [
            (diagnostic, diagnostic_run.replace("! ", "") + positive, "must be negated"),
            (diagnostic, diagnostic_run + negative_only, "missing a nonempty positive"),
            (diagnostic, diagnostic_run.replace("! %zomc", "echo ! %zomc") + positive,
             "missing a %zomc"),
            (diagnostic, diagnostic_run.replace("! ", ""), "must be negated"),
            (artifact, artifact_run + negative_only, "missing a nonempty positive"),
            (artifact, artifact_run + "// CHECK:  \n", "missing a nonempty positive"),
            (artifact, artifact_run.replace(filecheck_run, "") + positive, "missing a %FileCheck"),
            (artifact, artifact_run.replace("--input-file", "--check-prefix=MIR --input-file")
             + positive + "// MIR: built-mir\n", "default CHECK assertions must be used"),
            (artifact, artifact_run + filecheck_run.replace("--input-file", "--check-prefix MIR --input-file")
             + positive + "// MIR-NOT: unexpected artifact record\n", "missing a nonempty positive MIR assertion"),
            (artifact, artifact_run.replace("--dump-hir", "--check") + positive, "cannot use --check"),
            (artifact, artifact_run.replace("--dump-hir ", "") + positive, "must emit an artifact"),
            (artifact, artifact_run.replace("--dump-hir", "--emit=") + positive, "must emit an artifact"),
            (artifact, artifact_run.replace("%zomc", "! %zomc") + positive, "must succeed"),
        ]
        mutations.extend(
            (artifact, artifact_run + directive + positive, "diagnostic CHECK-NOT assertions")
            for directive in (
                "// CHECK-NOT: internal compiler error\n",
                "// CHECK-NOT: Error [\n",
                "// MIR-NOT: Internal Compiler Error\n",
                "// BUILT-NOT: eRrOr [\n",
            )
        )
        mutations.extend(
            (artifact, artifact_run + f"// CHECK-NEXT: module {fragment}\n", "host target triple")
            for fragment in (*TARGET_HEX, "7838365F3634")
        )
        mutations.extend(
            (artifact, artifact_run + f"// CHECK-LITERAL: {path}name/source.zom\n", "absolute machine path")
            for path in MACHINE_PATHS
        )
        missing_pairs = 0
        for layer, run, original_source in (
            ("diagnostics", diagnostic_run, "bad.zom"),
            ("hir", artifact_run, "%corpus/good.zom"),
        ):
            fixture = root / layer / "chapter" / "nested"
            source = fixture / "Inputs" / "local.zom"
            paired = fixture / "local.check"
            source.parent.mkdir(parents=True)
            source.touch()
            problems = check_expectations(root)[1]
            if problems != [f"{source.relative_to(root)}: missing paired {paired.relative_to(root)}"]:
                raise RuntimeError(f"expected a missing pair for {source}, found {problems}")
            missing_pairs += 1

            reference = "%S/Inputs/local.zom"
            paired.write_text(run.replace(original_source, f'"{reference}"') + positive, encoding="ascii")
            if problems := check_expectations(root)[1]:
                raise RuntimeError(f"valid input pair was rejected: {problems}")
            mutations.extend(
                (paired, mutation + positive, f"uses {reference} as its source")
                for mutation in (
                    run.replace(original_source, "%S/Inputs/other.zom"),
                    run.replace(original_source, "%corpus/local.zom"),
                    run + f"// CHECK: {reference}\n",
                    run + f"// RUN: echo {reference}\n",
                    run + f"// RUN:\n%zomc compile --dump-hir {reference}\n",
                    run.replace(original_source, f"other.zom # {reference}"),
                    run.replace(original_source, f"other.zom {reference}"),
                    run.replace(original_source, f"-o {reference}"),
                    run.replace(original_source, f">& {reference}"),
                )
            )
        for path, mutation, expected in mutations:
            original = path.read_text(encoding="ascii")
            path.write_text(mutation, encoding="ascii")
            problems = check_expectations(root)[1]
            if not any(expected in problem for problem in problems):
                raise RuntimeError(f"expected {expected!r} for {mutation!r}, found {problems}")
            path.write_text(original, encoding="ascii")
    print(f"conformance expectations hygiene self-test: {len(mutations) + missing_pairs} mutations rejected")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--check", action="store_true")
    mode.add_argument("--self-test", action="store_true")
    args = parser.parse_args()
    if args.self_test:
        self_test()
        return 0

    counts, problems = check_expectations(EXPECTATIONS)
    if problems:
        print("\n".join(problems), file=sys.stderr)
        return 1
    print(f"conformance expectations hygiene: {counts['diagnostics']} diagnostics, {counts['hir']} artifacts")
    return 0


if __name__ == "__main__":
    sys.exit(main())
