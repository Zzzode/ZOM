#!/usr/bin/env python3
"""Check compiler module dependencies and namespace ownership."""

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
PREPROCESSOR_DIRECTIVE = re.compile(r"^[^\S\n]*\#[^\n]*", re.MULTILINE)
CPP_IDENTIFIER = r"[A-Za-z_][A-Za-z_0-9]*"
NAMESPACE_COMPONENT = rf"(?:inline\s+)?{CPP_IDENTIFIER}"
CPP_SCOPE = re.compile(
    rf"\b(?:inline\s+)?namespace\b\s*(?:\[\[.*?\]\]\s*)*"
    rf"(?P<namespace>(?:{NAMESPACE_COMPONENT}(?:\s*::\s*{NAMESPACE_COMPONENT})*)?)\s*\{{"
    r"|[{}]",
    re.DOTALL,
)
FORWARD_DECLARATIONS = re.compile(
    rf"\s*(?:(?:(?:class|struct|union)\s+{CPP_IDENTIFIER}"
    rf"|enum\s+(?:class\s+|struct\s+)?{CPP_IDENTIFIER}(?:\s*:\s*{CPP_IDENTIFIER}"
    rf"(?:\s*::\s*{CPP_IDENTIFIER})*)?)\s*;\s*)*"
)
EXTRACTED_MODULES = {"artifact", "interface", "package", "target", "workspace"}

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


def splice_cpp_lines(source: str) -> tuple[str, list[int]]:
    splice_offsets = []
    removed_characters = 0

    def splice(match: re.Match[str]) -> str:
        nonlocal removed_characters
        splice_offsets.append(match.start() - removed_characters)
        removed_characters += len(match[0])
        return ""

    return LINE_SPLICE.sub(splice, source), splice_offsets


def compiler_includes(source: str) -> Iterator[tuple[int, str]]:
    """Read quoted directives after C++ line splicing and comment replacement."""

    def mask(match: re.Match[str]) -> str:
        if match["comment"] is not None:
            return " " * len(match[0])
        if match["raw"] is not None:
            # A raw string is one token even when its contents span lines.
            return "@" + " " * (len(match[0]) - 1)
        return match[0]

    spliced, splice_offsets = splice_cpp_lines(source)
    masked = QUOTED_OR_COMMENT.sub(mask, spliced)
    line_number = 1
    previous_offset = 0
    for match in INCLUDE.finditer(masked):
        offset = match.start("hash")
        line_number += spliced.count("\n", previous_offset, offset)
        yield line_number + bisect_right(splice_offsets, offset), match["header"]
        previous_offset = offset


def forbidden_namespaces(module: str) -> set[str]:
    forbidden = {"driver"} if module != "driver" else set()
    if module in EXTRACTED_MODULES:
        forbidden.add("ir")
    if module == "checker":
        forbidden.add("module_interface")
    return forbidden


def foreign_namespace_definitions(
    source: str, forbidden: set[str]
) -> Iterator[tuple[int, str]]:
    """Find namespace bodies that introduce foreign symbols beyond type forwards."""
    if not forbidden:
        return
    spliced, splice_offsets = splice_cpp_lines(source)
    if "namespace" not in spliced or not any(name in spliced for name in forbidden):
        return

    def mask(match: re.Match[str]) -> str:
        return re.sub(r"[^\n]", " ", match[0])

    code = PREPROCESSOR_DIRECTIVE.sub(mask, QUOTED_OR_COMMENT.sub(mask, spliced))

    # Track namespace paths and the start of each open body's direct declarations.
    # A None path marks a non-namespace brace scope, whose contents cannot open a namespace.
    scopes: list[tuple[tuple[str, ...] | None, int]] = [((), 0)]
    reported: set[tuple[str, ...]] = set()
    for event in CPP_SCOPE.finditer(code):
        path, body_start = scopes[-1]
        closing = event[0] == "}"
        name = event["namespace"]
        if (
            path is not None
            and len(path) >= 3
            and path[:2] == ("zomlang", "compiler")
            and path[2] in forbidden
            and path not in reported
        ):
            # Include an ordinary opening brace so a type/function body fails the match.
            end = event.start() if closing or name is not None else event.end()
            forwards = FORWARD_DECLARATIONS.match(code, body_start, end)
            offset = forwards.end() if forwards else body_start
            if offset < end:
                line = spliced.count("\n", 0, offset) + bisect_right(splice_offsets, offset) + 1
                reported.add(path)
                yield line, "::".join(path)

        if closing:
            if len(scopes) > 1:
                scopes.pop()
                scopes[-1] = scopes[-1][0], event.end()
        elif name is not None and path is not None:
            parts = (
                tuple(part.split()[-1] for part in name.split("::"))
                if name else ("<anonymous>",)
            )
            scopes.append((path + parts, event.end()))
        else:
            scopes.append((None, 0))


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
        forbidden = forbidden_namespaces(module)
        for path in sorted((compiler / module).rglob("*")):
            if path.suffix not in SOURCE_SUFFIXES or not path.is_file():
                continue
            source = path.read_text(encoding="utf-8")
            relative = path.relative_to(root)
            for line_number, namespace in foreign_namespace_definitions(source, forbidden):
                errors.append(f"{relative}:{line_number}: foreign namespace definition: {namespace}")
            for line_number, include in compiler_includes(source):
                header = posixpath.normpath(include)
                parts = header.split("/")
                if len(parts) < 3 or parts[0] != "compiler" or parts[1] == module:
                    continue
                dependency = parts[1]
                graph[module].add(dependency)
                graph.setdefault(dependency, set())
                location = f"{relative}:{line_number}"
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
        (root / "compiler/driver/session.h").write_text(
            "namespace zomlang::compiler::driver { class CompilerSession {}; }\n",
            encoding="utf-8",
        )
        (root / "compiler/artifact/link.h").write_text(
            '// namespace zomlang::compiler::driver { struct Decoy {}; }\n'
            'constexpr auto text = R"src(namespace zomlang::compiler::ir { int decoy; })src";\n'
            'namespace zomlang { namespace compiler::driver { class CompilerSession; } }\n'
            'namespace zomlang::compiler::ir {\n'
            'class IrDiagnosticProjector;\n'
            'inline namespace detail { enum class State; }\n'
            '}\n'
            'namespace zomlang::compiler::artifact { void link() {} }\n'
            'namespace zomlang::compiler::query {\n'
            'template <> class CapabilityFailureContract<artifact::Link> {};\n'
            '}\n',
            encoding="utf-8",
        )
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
            (
                "binder/stray-driver.cc",
                "namespace zomlang::compiler::driver { class CompilerSession; void stray() {} }",
                "foreign namespace definition: zomlang::compiler::driver",
            ),
            (
                "checker/stray-interface.h",
                "namespace zomlang::compiler::module_interface { struct Stray {}; }",
                "foreign namespace definition: zomlang::compiler::module_interface",
            ),
            (
                "target/stray-ir.cc",
                "namespace zomlang { namespace compiler::ir { namespace detail { int stray; } } }",
                "foreign namespace definition: zomlang::compiler::ir::detail",
            ),
            (
                "artifact/stray-ir.h",
                "namespace zomlang :: compiler :: ir {\n"
                "class IrDiagnosticProjector;\n"
                "using Stray = int;\n"
                "}\n",
                "compiler/artifact/stray-ir.h:3: foreign namespace definition: zomlang::compiler::ir",
            ),
            (
                "ide/stray-inline.h",
                "name\\\nspace zomlang::compiler::inline driver { class Stray {}; }",
                "foreign namespace definition: zomlang::compiler::driver",
            ),
            *(
                (
                    f"{module}/stray-namespace.inc",
                    "namespace zomlang::compiler::dr\\\niver::detail {\n"
                    "struct Stray {};\n"
                    "}\n",
                    f"compiler/{module}/stray-namespace.inc:3: "
                    "foreign namespace definition: zomlang::compiler::driver::detail",
                )
                for module in sorted(EXTRACTED_MODULES)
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
