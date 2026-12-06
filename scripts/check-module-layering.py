#!/usr/bin/env python3
"""Check direct include dependencies between compiler modules."""

import argparse
import posixpath
import re
import sys
from bisect import bisect_right
from collections.abc import Iterator
from pathlib import Path
from tempfile import TemporaryDirectory


ROOT = Path(__file__).resolve().parents[1]
SOURCE_SUFFIXES = {".h", ".cc", ".inc", ".def"}
LINE_SPLICE = re.compile(r"\\[^\S\n]*\n")
QUOTED_OR_COMMENT = re.compile(
    r"(?P<comment>//[^\n]*|/\*.*?\*/)"
    r'|(?P<raw>R"(?P<delimiter>[^ ()\\\t\v\f\n]{0,16})\(.*?\)(?P=delimiter)")'
    r'|"(?:[^"\\\n]|\\[^\n])*"'
    r"|(?<!\w)(?:u8|u|U|L)?'(?:[^'\\\n]|\\[^\n])*'",
    re.DOTALL,
)
INCLUDE = re.compile(
    r'^[^\S\n]*(?P<hash>\#)[^\S\n]*include[^\S\n]*"(?P<header>compiler/[^"\n]+)"',
    re.MULTILINE,
)

MODULE_LAYERS = (
    ("basic", "syntax"),
    ("identity", "lsp", "source", "trace"),
    ("ast", "diagnostics", "target", "type"),
    ("lexer", "package", "query"),
    ("cst",),
    ("format", "parser"),
    ("binder", "ide"),
    ("workspace",),
    ("checker",),
    ("ir",),
    ("artifact", "interface"),
    ("hir",),
    ("mir",),
    ("lir", "ownership"),
    ("backend", "mono"),
    ("driver",),
)

ALLOWED_MODULE_DEPENDENCIES = {
    "basic": set(),
    "syntax": set(),
    "identity": {"basic", "syntax"},
    "lsp": {"basic"},
    "source": {"basic"},
    "trace": {"basic"},
    "ast": {"identity", "source", "syntax"},
    "diagnostics": {"basic", "identity", "source"},
    "target": {"basic", "identity"},
    "type": {"basic", "identity"},
    "lexer": {"basic", "diagnostics", "source", "syntax"},
    "package": {"basic", "diagnostics", "identity", "target"},
    "query": {"basic", "identity", "target"},
    "cst": {"ast", "basic", "diagnostics", "identity", "lexer", "source", "syntax"},
    "format": {"basic", "cst", "syntax"},
    "parser": {
        "ast", "basic", "cst", "diagnostics", "identity", "lexer", "query",
        "source", "syntax", "trace",
    },
    "binder": {
        "ast", "basic", "diagnostics", "identity", "parser", "query", "source",
        "syntax",
    },
    "ide": {"ast", "diagnostics", "identity", "parser", "query", "source", "syntax"},
    "workspace": {
        "ast", "basic", "binder", "diagnostics", "identity", "package", "parser",
        "query", "type",
    },
    "checker": {
        "ast", "basic", "binder", "diagnostics", "identity", "parser", "source",
        "type", "workspace",
    },
    "ir": {"basic", "checker", "diagnostics", "identity", "target"},
    "artifact": {"basic", "identity", "ir", "target"},
    "interface": {"basic", "binder", "checker", "identity", "ir"},
    "hir": {"ast", "basic", "binder", "checker", "identity", "interface", "ir", "type"},
    "mir": {"basic", "checker", "hir", "identity", "ir", "type"},
    "lir": {"artifact", "basic", "checker", "identity", "ir", "mir", "type"},
    "ownership": {
        "basic", "checker", "diagnostics", "hir", "identity", "interface", "ir",
        "mir", "type",
    },
    "backend": {"lir", "target"},
    "mono": {"basic", "checker", "identity", "ir", "mir", "ownership", "type"},
    "driver": {
        "ast", "basic", "binder", "checker", "diagnostics", "hir", "identity",
        "interface", "ir", "mir", "mono", "ownership", "package", "parser",
        "query", "source", "target", "type", "workspace",
    },
}


def compiler_includes(source: str) -> Iterator[tuple[int, str]]:
    """Read quoted directives after C++ line splicing and comment replacement."""
    splice_offsets = []
    removed_characters = 0

    def splice(match: re.Match[str]) -> str:
        nonlocal removed_characters
        splice_offsets.append(match.start() - removed_characters)
        removed_characters += len(match[0])
        return ""

    def mask(match: re.Match[str]) -> str:
        if match["comment"] is not None:
            return " " * len(match[0])
        if match["raw"] is not None:
            # A raw string is one token even when its contents span lines.
            return "@" + " " * (len(match[0]) - 1)
        return match[0]

    spliced = LINE_SPLICE.sub(splice, source)
    masked = QUOTED_OR_COMMENT.sub(mask, spliced)
    line_number = 1
    previous_offset = 0
    for match in INCLUDE.finditer(masked):
        offset = match.start("hash")
        line_number += spliced.count("\n", previous_offset, offset)
        yield line_number + bisect_right(splice_offsets, offset), match["header"]
        previous_offset = offset


def cyclic_components(graph: dict[str, set[str]]) -> list[list[str]]:
    """Find the nontrivial strongly connected components with Tarjan's algorithm."""
    indices: dict[str, int] = {}
    lowlinks: dict[str, int] = {}
    stack: list[str] = []
    on_stack: set[str] = set()
    cycles: list[list[str]] = []

    def visit(module: str) -> None:
        indices[module] = lowlinks[module] = len(indices)
        stack.append(module)
        on_stack.add(module)

        for dependency in sorted(graph[module]):
            if dependency not in indices:
                visit(dependency)
                lowlinks[module] = min(lowlinks[module], lowlinks[dependency])
            elif dependency in on_stack:
                lowlinks[module] = min(lowlinks[module], indices[dependency])

        if lowlinks[module] == indices[module]:
            component = []
            while True:
                member = stack.pop()
                on_stack.remove(member)
                component.append(member)
                if member == module:
                    break
            if len(component) > 1:
                cycles.append(sorted(component))

    for module in sorted(graph):
        if module not in indices:
            visit(module)
    return sorted(cycles)


def check(root: Path) -> tuple[list[str], int, int]:
    errors = []
    layer_of = {
        module: index for index, layer in enumerate(MODULE_LAYERS) for module in layer
    }
    declared_modules = set(layer_of)
    for module in sorted(declared_modules ^ ALLOWED_MODULE_DEPENDENCIES.keys()):
        errors.append(f"Module {module} needs both a layer and a dependency declaration")
    for module, dependencies in ALLOWED_MODULE_DEPENDENCIES.items():
        for dependency in sorted(dependencies):
            if layer_of.get(dependency, len(MODULE_LAYERS)) >= layer_of.get(module, -1):
                errors.append(f"Allowlist edge {module} -> {dependency} must point downward")

    compiler = root / "compiler"
    modules = {path.name for path in compiler.iterdir() if path.is_dir()}
    graph: dict[str, set[str]] = {module: set() for module in modules}
    for module in sorted(modules - declared_modules):
        errors.append(f"Compiler module {module} has no declared layer")
    for module in sorted(declared_modules - modules):
        errors.append(f"Declared module directory compiler/{module} is missing")

    for module in sorted(modules):
        allowed = ALLOWED_MODULE_DEPENDENCIES.get(module, set())
        for path in sorted((compiler / module).rglob("*")):
            if path.suffix not in SOURCE_SUFFIXES or not path.is_file():
                continue
            for line_number, include in compiler_includes(path.read_text(encoding="utf-8")):
                header = posixpath.normpath(include)
                parts = header.split("/")
                if len(parts) < 3 or parts[0] != "compiler" or parts[1] == module:
                    continue
                dependency = parts[1]
                graph[module].add(dependency)
                graph.setdefault(dependency, set())
                location = f"{path.relative_to(root)}:{line_number}"
                if dependency not in allowed:
                    errors.append(
                        f"{location}: undeclared dependency {module} -> {dependency}: {header}"
                    )
                if parts[-1].endswith("-internal.h"):
                    errors.append(f"{location}: cross-module private include: {header}")

    for component in cyclic_components(graph):
        errors.append(f"Compiler include cycle (SCC): {', '.join(component)}")
    return errors, len(modules), sum(len(dependencies) for dependencies in graph.values())


def self_test() -> list[str]:
    with TemporaryDirectory(prefix="zom-module-layering-") as directory:
        root = Path(directory)
        for layer in MODULE_LAYERS:
            for module in layer:
                (root / "compiler" / module).mkdir(parents=True)
        (root / "tests").mkdir()
        (root / "tests/test.cc").write_text(
            '#include "compiler/ast/tree-internal.h"\n', encoding="utf-8"
        )
        (root / "compiler/ast/tree.h").write_text(
            '# include "compiler/syntax/kinds.inc"\n'
            '#include "compiler/ast/tree-internal.h"\n'
            '/* Example:\n#include "compiler/driver/session.h"\n*/\n'
            'constexpr auto example = R"src(\n#include "compiler/driver/session.h"\n)src";\n',
            encoding="utf-8",
        )
        (root / "compiler/syntax/kinds.inc").touch()
        (root / "compiler/ast/tree-internal.h").touch()
        (root / "compiler/syntax/kinds-internal.h").touch()
        (root / "compiler/driver/session.h").touch()
        baseline_errors, _, _ = check(root)
        if baseline_errors:
            return [f"Valid baseline rejected: {error}" for error in baseline_errors]

        mutations = (
            (
                "syntax/kinds.def",
                '#include "compiler/ast/tree.h"\n',
                "Compiler include cycle (SCC): ast, syntax",
            ),
            (
                "source/source.cc",
                '#include "compiler/syntax/kinds.inc"\n',
                "undeclared dependency source -> syntax",
            ),
            (
                "ast/private.inc",
                '#include "compiler/syntax/kinds-internal.h"\n',
                "cross-module private include",
            ),
            (
                "backend/backend.cc",
                '#/* comment\n*/ inc\\\nlude /* comment */ "compiler/driver/session.h"\n',
                "compiler/backend/backend.cc:1: undeclared dependency backend -> driver",
            ),
        )
        failures = []
        for filename, source, expected in mutations:
            path = root / "compiler" / filename
            path.write_text(source, encoding="utf-8")
            errors, _, _ = check(root)
            path.unlink()
            if not any(expected in error for error in errors):
                failures.append(f"Mutation {filename} did not report {expected}")
        return failures


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--check", action="store_true")
    mode.add_argument("--self-test", action="store_true")
    args = parser.parse_args()

    if args.self_test:
        errors = self_test()
        success = "module layering self-test: passed"
    else:
        errors, modules, edges = check(ROOT)
        success = f"module layering: {modules} modules, {edges} direct dependencies, 0 cyclic SCCs"
    if errors:
        for error in errors:
            print(error, file=sys.stderr)
        return 1
    print(success)
    return 0


if __name__ == "__main__":
    sys.exit(main())
