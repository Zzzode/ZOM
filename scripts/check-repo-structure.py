#!/usr/bin/env python3
"""Check repository layout, source inventories, and naming conventions."""

import argparse
import re
import sys
from collections import defaultdict
from collections.abc import Iterator
from pathlib import Path
from tempfile import TemporaryDirectory


ROOT = Path(__file__).resolve().parents[1]
REQUIRED_TOOLS = (
    "tools/zomc/CMakeLists.txt",
    "tools/debuggers/gdb/zomlang_gdb.py",
    "tools/debuggers/lldb/zomlang_lldb.py",
)
REQUIRED_SYMLINKS = {"CLAUDE.md": "AGENTS.md", ".claude": ".codex"}
KEBAB_FILENAME = re.compile(r"[a-z0-9]+(?:-[a-z0-9]+)*(?:\.[a-z0-9]+(?:-[a-z0-9]+)*)*")
MAX_HAND_AUTHORED_SOURCE_LINES = 1500
GENERATED_SOURCE_TABLES = {
    "compiler/identity/text/unicode-normalization-data.cc",
    "compiler/syntax/unicode-data.cc",
}
# Existing ceilings follow wc -l. Lower them when shrinking a file and remove
# the entry once the file fits within the common limit.
LEGACY_LARGE_SOURCE_LIMITS: dict[str, int] = {
    "compiler/artifact/link/invoke-linker.cc": 1543,
    "compiler/artifact/publication/executable-publication.cc": 1900,
    "compiler/binder/stable/stable-binding-codec.cc": 2507,
    "compiler/checker/body/body-bindings.cc": 1627,
    "compiler/checker/body/body-call-resolution.cc": 2163,
    "compiler/checker/body/body-types.cc": 2426,
    "compiler/checker/facts/dispatch-facts.cc": 1594,
    "compiler/diagnostics/fact/diagnostic-fact.cc": 1787,
    "compiler/driver/session/package-workspace.cc": 1708,
    "compiler/hir/build/collect-closure-bodies.cc": 2045,
    "compiler/hir/build/collect-loop-facts.cc": 1671,
    "compiler/interface/module-interface.cc": 1955,
    "compiler/lexer/lexer.cc": 1542,
    "compiler/lir/mir-to-lir.cc": 2124,
    "compiler/mir/built-mir.cc": 2154,
    "compiler/ownership/facts/init.cc": 1645,
    "compiler/ownership/overlay/ownership-event-overlay.cc": 2494,
    "compiler/package/manifest-parser.cc": 1755,
    "compiler/package/package-resolver.cc": 1926,
    "compiler/query/query-database.cc": 2022,
    "compiler/workspace/materialization/materialized-module-skeleton-query.cc": 2339,
    "compiler/workspace/materialization/materialized-owner-body-query.cc": 1548,
    "compiler/workspace/query/binding/active-identity-membership-query.cc": 2338,
    "compiler/workspace/query/module-graph/materialized-module-graph-query.cc": 1565,
    "compiler/workspace/query/module-graph/module-skeleton-query.cc": 2425,
}
CMAKE_TOKEN = re.compile(
    r"(?P<comment>\#(?:\[(?P<comment_equals>=*)\[.*?\](?P=comment_equals)\]|[^\n]*))"
    r'|"(?P<quoted>(?:\\.|[^"\\])*)"'
    r"|\[(?P<bracket_equals>=*)\[(?P<bracket>.*?)\](?P=bracket_equals)\]"
    r'|(?:\\.|[^\s()#"\[\\])+|[()\[]',
    re.DOTALL,
)


def cmake_globs(source: str) -> Iterator[tuple[int, str]]:
    """Find literal file(GLOB) and file(GLOB_RECURSE) commands."""
    depth = 0
    previous = None
    file_command = None
    for token in CMAKE_TOKEN.finditer(source):
        if token["comment"] is not None:
            continue
        value = token[0]

        if file_command is not None:
            # CMake expands each unquoted list element into a separate argument.
            operation = token["bracket"] or token["quoted"] or value.lstrip(";").partition(";")[0]
            if not operation:
                continue
            operation = operation.removeprefix("\n").upper()
            if operation in {"GLOB", "GLOB_RECURSE"}:
                line = source.count("\n", 0, file_command.start()) + 1
                yield line, operation
            file_command = None

        if value == "(":
            if depth == 0 and previous is not None and previous[0].lower() == "file":
                file_command = previous
            depth += 1
        elif value == ")":
            depth -= 1
        previous = token


def check_source_sizes(
    root: Path, sources: list[Path], legacy_limits: dict[str, int]
) -> list[str]:
    errors = []
    remaining = set(legacy_limits)
    for path in sources:
        relative = path.relative_to(root)
        name = relative.as_posix()
        if "generated" in relative.parts[:-1] or name in GENERATED_SOURCE_TABLES:
            continue

        lines = path.read_bytes().count(b"\n")
        if name in legacy_limits:
            remaining.remove(name)
            if lines <= MAX_HAND_AUTHORED_SOURCE_LINES:
                errors.append(f"{name}: remove the stale source-size entry ({lines} lines)")
            elif lines > legacy_limits[name]:
                errors.append(f"{name}: {lines} lines exceeds recorded ceiling {legacy_limits[name]}")
        elif lines > MAX_HAND_AUTHORED_SOURCE_LINES:
            errors.append(
                f"{name}: {lines} lines exceeds the hand-authored source limit "
                f"{MAX_HAND_AUTHORED_SOURCE_LINES}"
            )

    for name in sorted(remaining):
        errors.append(f"{name}: source-size entry has no hand-authored compiler source")
    return errors


def check(root: Path, legacy_limits: dict[str, int] = LEGACY_LARGE_SOURCE_LIMITS) -> list[str]:
    errors = []
    utils = root / "utils"
    if utils.exists() or utils.is_symlink():
        errors.append("utils: use tools/ for developer utilities")
    for path in REQUIRED_TOOLS:
        if not (root / path).is_file():
            errors.append(f"{path}: required tool file is missing")

    for path, target in REQUIRED_SYMLINKS.items():
        link = root / path
        if not link.is_symlink() or link.readlink() != Path(target) or not link.exists():
            errors.append(f"{path}: required symlink to {target}")

    for directory in ("compiler", "tools"):
        for path in sorted((root / directory).rglob("CMakeLists.txt")):
            if not path.is_file():
                continue
            for line, operation in cmake_globs(path.read_text(encoding="utf-8")):
                errors.append(
                    f"{path.relative_to(root)}:{line}: file({operation}) violates "
                    "the explicit source list rule"
                )

    basenames = defaultdict(list)
    compiler_sources = []
    for path in sorted((root / "compiler").rglob("*")):
        if not (path.is_file() or path.is_symlink()):
            continue
        relative = path.relative_to(root)
        if path.suffix in {".h", ".cc"}:
            basenames[path.name].append(relative.as_posix())
        if path.suffix == ".cc" and path.is_file():
            compiler_sources.append(path)
        if path.suffix == ".inc" and "generated" not in relative.parts[:-1]:
            errors.append(
                f"{relative}: reserve .inc files for generated/ directories "
                "and use .def for hand-authored X-Macro tables"
            )
    for basename, paths in sorted(basenames.items()):
        if len(paths) > 1:
            errors.append(f"duplicate compiler basename {basename}: {', '.join(paths)}")
    errors.extend(check_source_sizes(root, compiler_sources, legacy_limits))

    for path in sorted((root / "scripts").rglob("*")):
        relative = path.relative_to(root)
        if "__pycache__" in relative.parts[:-1]:
            continue
        if (path.is_file() or path.is_symlink()) and not KEBAB_FILENAME.fullmatch(path.name):
            errors.append(f"{relative}: use a kebab-case filename")
    return errors


def self_test() -> list[str]:
    with TemporaryDirectory(prefix="zom-repo-structure-") as directory:
        root = Path(directory)

        def write(path: str, content: str = "") -> Path:
            file = root / path
            file.parent.mkdir(parents=True, exist_ok=True)
            file.write_text(content, encoding="utf-8")
            return file

        for path in REQUIRED_TOOLS:
            write(path)
        write("AGENTS.md")
        (root / ".codex").mkdir()
        for path, target in REQUIRED_SYMLINKS.items():
            (root / path).symlink_to(target)

        write("compiler/ast/tree.h")
        write("compiler/ast/tree.cc")
        write("compiler/hir/hir-node-records.def")
        write("compiler/syntax/generated/detail/node-kind.inc")
        write("scripts/codegen/generate-tree.py")
        write("scripts/codegen/__pycache__/generate_tree.cpython-312.pyc")
        write(
            "compiler/CMakeLists.txt",
            "# file(GLOB EXAMPLE *.cc)\n"
            "#[=[\nfile(GLOB_RECURSE EXAMPLE *.cc)\n]=]\n"
            'file(READ "example.txt" EXAMPLE)\n'
            'message("Example:\nfile(GLOB EXAMPLE *.cc)")\n'
            "message(file(GLOB EXAMPLE *.cc))\n",
        )
        large_source = "compiler/ast/large-tree.cc"
        limit = MAX_HAND_AUTHORED_SOURCE_LINES
        ceiling = limit + 2
        legacy_limits = {large_source: ceiling}
        write(large_source, "\n" * ceiling)
        write("compiler/ast/source-at-limit.cc", "\n" * limit + "// Unterminated line")
        write("compiler/ast/generated/detail/large-table.cc", "\n" * (limit + 10))
        for path in GENERATED_SOURCE_TABLES:
            write(path, "\n" * (limit + 10))

        baseline = check(root, legacy_limits)
        if baseline:
            return [f"Valid fixture rejected: {error}" for error in baseline]

        failures = []

        def expect(mutation: str, diagnostic: str) -> None:
            errors = check(root, legacy_limits)
            if not any(diagnostic in error for error in errors):
                failures.append(f"Mutation {mutation} did not report {diagnostic}")

        extra = write("compiler/ast/new-large-tree.cc", "\n" * (limit + 1))
        expect("oversized new source", f"{limit + 1} lines exceeds the hand-authored source limit")
        extra.unlink()
        extra = write("compiler/ast/generated-tree-table.cc", "\n" * (limit + 1))
        expect("generated-looking name outside generated directory", f"{extra.relative_to(root)}:")
        extra.unlink()
        write(large_source, "\n" * (ceiling + 1))
        expect("growth beyond the recorded ceiling", f"{ceiling + 1} lines exceeds recorded ceiling")
        write(large_source, "\n" * limit)
        expect("source shrinks to the common limit", f"{large_source}: remove the stale")
        (root / large_source).unlink()
        expect("source removed", f"{large_source}: source-size entry has no hand-authored")
        write(large_source, "\n" * (ceiling - 1))
        if errors := check(root, legacy_limits):
            failures.extend(f"Shrunken source rejected: {error}" for error in errors)

        utils = root / "utils"
        utils.mkdir()
        expect("utils directory", "utils: use tools/")
        utils.rmdir()
        utils.symlink_to("missing")
        expect("dangling utils symlink", "utils: use tools/")
        utils.unlink()

        for path in REQUIRED_TOOLS:
            (root / path).unlink()
            expect(f"remove {path}", f"{path}: required tool file is missing")
            write(path)

        for path, target in REQUIRED_SYMLINKS.items():
            link = root / path
            diagnostic = f"{path}: required symlink to {target}"
            link.unlink()
            expect(f"remove {path}", diagnostic)
            write(path, target)
            expect(f"regular file at {path}", diagnostic)
            link.unlink()
            link.symlink_to("tools")
            expect(f"wrong target for {path}", diagnostic)
            link.unlink()
            link.symlink_to(target)

        mutations = (
            ("compiler/ast/CMakeLists.txt", "file(GLOB SOURCES *.cc)", ":1: file(GLOB)"),
            (
                "tools/extra/CMakeLists.txt",
                "# Sources\nFILE ( #[=[ comment ]=]\n GLOB_RECURSE SOURCES *.cc)",
                ":2: file(GLOB_RECURSE)",
            ),
            ("tools/quoted/CMakeLists.txt", 'file("GLOB" SOURCES *.cc)', ":1: file(GLOB)"),
            ("tools/list/CMakeLists.txt", "file(GLOB;SOURCES;*.cc)", ":1: file(GLOB)"),
            (
                "tools/bracket/CMakeLists.txt",
                "file([=[\nGLOB_RECURSE]=] SOURCES *.cc)",
                ":1: file(GLOB_RECURSE)",
            ),
            ("compiler/hir/tree.h", "", "duplicate compiler basename tree.h"),
            ("compiler/hir/tree.cc", "", "duplicate compiler basename tree.cc"),
            ("compiler/hir/not-generated/table.inc", "", "reserve .inc files for generated/"),
            ("scripts/codegen/invalid_name.py", "", "use a kebab-case filename"),
            ("scripts/InvalidName.sh", "", "use a kebab-case filename"),
        )
        for path, content, diagnostic in mutations:
            file = write(path, content)
            expect(f"add {path}", diagnostic)
            file.unlink()
        return failures


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--check", action="store_true")
    mode.add_argument("--self-test", action="store_true")
    args = parser.parse_args()

    errors = self_test() if args.self_test else check(ROOT)
    if errors:
        for error in errors:
            print(error, file=sys.stderr)
        return 1
    check_name = "repository structure self-test" if args.self_test else "repository structure"
    print(f"{check_name}: passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
