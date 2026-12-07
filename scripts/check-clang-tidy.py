#!/usr/bin/env python3
"""Run clang-tidy on changed or explicitly selected ZOM translation units."""

from __future__ import annotations

import argparse
from collections import defaultdict
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[1]
SOURCE_ROOTS = ("compiler", "tools", "runtime")
EXCLUDED_DIRECTORIES = {"generated", "third-party", "thirdparty", "vendor"}
GENERATED_SOURCES = {
    Path("compiler/identity/text/unicode-normalization-data.cc"),
    Path("compiler/syntax/unicode-data.cc"),
}
SOURCE_EXTENSIONS = {".cc", ".h"}
LLVM_BACKEND = ("compiler", "backend", "llvm")
GENERATED_HEADER = Path("compiler/query/query-descriptor-inventory.generated.h")
PREPARE_DEBUG = (
    "Prepare the Debug database and its generated header with "
    "'cmake --preset debug' and "
    "'cmake --build --preset debug --target query-descriptor-inventory'."
)
INCLUDE = re.compile(r'^[ \t]*#[ \t]*include[ \t]*[<"]([^>"\n]+)[>"]', re.MULTILINE)
POSIX_REGEX_METACHARACTERS = re.compile(r"([.\[\]\\*^$+?{}|()])")


class TidyError(Exception):
    """A clang-tidy gate failure."""


def find_clang_tidy(override: str | None) -> str:
    if override is not None:
        executable = shutil.which(override)
        if executable is None:
            raise TidyError(f"--clang-tidy is not executable: {override}")
    else:
        executable = shutil.which("clang-tidy") or shutil.which(
            "/opt/homebrew/opt/llvm/bin/clang-tidy"
        )
        if executable is None:
            raise TidyError("clang-tidy was not found. Install it or pass --clang-tidy.")
    return str(Path(executable).absolute())


def git(root: Path, *arguments: str) -> str:
    result = subprocess.run(
        ["git", "-C", str(root), *arguments], capture_output=True, check=False
    )
    if result.returncode:
        raise TidyError(f"git {' '.join(arguments)} failed: {os.fsdecode(result.stderr).strip()}")
    return os.fsdecode(result.stdout)


def changed_paths(root: Path, base: str | None) -> set[Path]:
    diff = ("diff", "--name-only", "--diff-filter=ACMR", "-z")
    event = os.environ.get("GITHUB_EVENT_NAME")
    if base is not None:
        commit = git(root, "rev-parse", "--verify", "--end-of-options", f"{base}^{{commit}}").strip()
        committed = git(root, *diff, f"{commit}...HEAD", "--")
    elif event == "pull_request":
        # The default Actions checkout is a merge commit with the base as parent one.
        committed = git(root, *diff, "HEAD^1", "HEAD", "--")
    elif event == "push":
        payload = Path(os.environ["GITHUB_EVENT_PATH"]).read_text(encoding="utf-8")
        before = json.loads(payload)["before"]
        if before == "0" * 40:
            committed = git(root, "ls-tree", "-r", "--name-only", "-z", "HEAD", "--")
        else:
            committed = git(root, *diff, before, "HEAD", "--")
    else:
        committed = git(
            root, "show", "--format=", "--diff-merges=first-parent", "--name-only",
            "--diff-filter=ACMR", "-z", "HEAD", "--",
        )

    unstaged = git(root, *diff, "--")
    staged = git(root, *diff, "--cached", "--")
    untracked = git(root, "ls-files", "--others", "--exclude-standard", "-z", "--", *SOURCE_ROOTS)
    return {
        relative_to_root(root / path, root)
        for path in (committed + unstaged + staged + untracked).split("\0")
        if path and (root / path).is_file()
    }


def is_owned(path: Path) -> bool:
    return (
        len(path.parts) > 1
        and path.parts[0] in SOURCE_ROOTS
        and EXCLUDED_DIRECTORIES.isdisjoint(path.parts[1:-1])
        and not path.stem.endswith(".generated")
        and path not in GENERATED_SOURCES
    )


def relative_to_root(path: Path, root: Path) -> Path:
    """Keep absolute out-of-tree paths out of the managed source inventory."""
    absolute = path.resolve()
    return absolute.relative_to(root) if absolute.is_relative_to(root) else absolute


def compile_units(build_dir: Path, root: Path) -> set[Path]:
    database = build_dir / "compile_commands.json"
    if not database.is_file():
        raise TidyError(f"Compilation database is missing: {database}. {PREPARE_DEBUG}")
    records = json.loads(database.read_text(encoding="utf-8"))
    paths = {
        relative_to_root(Path(record["directory"]) / record["file"], root)
        for record in records
    }
    # Runtime headers can have a pure C consumer in the same database.
    return {path for path in paths if path.suffix in {".cc", ".c"} and is_owned(path)}


def owned_headers(root: Path) -> set[Path]:
    return {
        relative
        for source_root in SOURCE_ROOTS
        for path in (root / source_root).rglob("*.h")
        if path.is_file() and is_owned(relative := relative_to_root(path, root))
    }


def reverse_includes(root: Path, headers: set[Path], units: set[Path]) -> dict[Path, set[Path]]:
    includers: dict[Path, set[Path]] = defaultdict(set)
    for including in headers | units:
        text = (root / including).read_text(encoding="utf-8")
        for include in INCLUDE.findall(text):
            local = including.parent / include
            header = local if local in headers else Path(include)
            if header in headers:
                includers[header].add(including)
    return includers


def representative(
    header: Path, units: set[Path], includers: dict[Path, set[Path]]
) -> Path:
    module = header.parts[:min(2, len(header.parts) - 1)]

    def priority(unit: Path) -> tuple[bool, bool, Path]:
        return unit.parts[:len(module)] != module, unit.suffix != ".cc", unit

    # Prefer the nearest includer, with a stable module-local choice for ties.
    frontier = {header}
    seen = set(frontier)
    while frontier:
        candidates = frontier & units
        if candidates:
            return min(candidates, key=priority)
        frontier = {path for item in frontier for path in includers.get(item, ())} - seen
        seen.update(frontier)

    # A module-local translation unit still exercises the module's normal flags.
    candidates = {unit for unit in units if unit.parts[:len(module)] == module}
    if candidates:
        return min(candidates, key=priority)
    raise TidyError(f"No compiled translation unit represents {header}.")


def choose_units(
    paths: set[Path], root: Path, build_dir: Path, units: set[Path],
    headers: set[Path], *, incremental: bool,
) -> set[Path]:
    cache = build_dir / "CMakeCache.txt"
    llvm_disabled = cache.is_file() and "ZOM_ENABLE_LLVM_BACKEND:BOOL=OFF" in (
        cache.read_text(encoding="utf-8").splitlines()
    )
    includers = reverse_includes(root, headers, units) if any(
        path.suffix == ".h" for path in paths
    ) else {}
    selected = set()
    for path in sorted(paths):
        if llvm_disabled and path.parts[:len(LLVM_BACKEND)] == LLVM_BACKEND:
            guidance = "Use --files with an LLVM-enabled database (--build-dir build-llvm)."
            if incremental:
                print(f"Skipping {path}; the LLVM backend is disabled in this build. {guidance}")
                continue
            raise TidyError(f"{path} requires the LLVM-enabled compile database. {guidance}")
        if path.suffix == ".h":
            unit = representative(path, units, includers)
            print(f"{path} -> {unit}")
        else:
            unit = path
            if unit not in units:
                raise TidyError(f"No compile command for {unit} in {build_dir / 'compile_commands.json'}.")
        selected.add(unit)
    return selected


def posix_literal(value: str) -> str:
    return POSIX_REGEX_METACHARACTERS.sub(r"\\\1", value)


def header_filter(root: Path, headers: set[Path]) -> str:
    if not headers:
        return "^$"
    # An exact inventory keeps build-tree and similarly named vendored headers
    # out of the diagnostics, even when their paths contain an owned directory name.
    directories: dict[Path, list[str]] = defaultdict(list)
    for header in sorted(headers):
        directories[header.parent].append(posix_literal(header.name))
    alternatives = "|".join(
        f"{posix_literal(directory.as_posix())}/({'|'.join(names)})"
        for directory, names in sorted(directories.items())
    )
    return f"^{posix_literal(root.as_posix())}/({alternatives})$"


def tidy_run(
    command: list[str], root: Path, unit: Path
) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [*command, str(root / unit)], cwd=root, check=False,
        text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
    )


def check_units(
    command: list[str], root: Path, selected: set[Path], headers: set[Path]
) -> None:
    scoped = [*command, f"--header-filter={header_filter(root, headers)}"]
    with ThreadPoolExecutor(max_workers=min(len(selected), os.cpu_count() or 1, 4)) as pool:
        ordered = sorted(selected)
        results = pool.map(lambda unit: tidy_run(scoped, root, unit), ordered)
        failed = []
        for unit, result in zip(ordered, results):
            if result.returncode:
                print(f"clang-tidy failed for {unit}:\n{result.stdout}", file=sys.stderr)
                failed.append(unit)
    if failed:
        raise TidyError(f"{len(failed)} of {len(selected)} translation unit(s) failed.")
    print(f"clang-tidy passed for {len(selected)} translation unit(s).")


def self_test(command: list[str]) -> None:
    with tempfile.TemporaryDirectory(prefix="zom clang-tidy.") as directory:
        root = Path(directory).resolve()
        unit = Path("compiler/sample/check.cc")
        wrapper = unit.with_name("include wrapper.h")
        owned = unit.with_name("owned.h")
        excluded_dirs = (
            "compiler/sample/generated", "compiler/sample/generated/compiler",
            "compiler/sample/third-party", "compiler/sample/thirdparty",
            "compiler/sample/vendor", "libraries/zc", "libraries/zc/compiler",
            "third-party/compiler",
        )
        bug = "return sizeof(sizeof(int));"

        def write(path: Path, source: str) -> None:
            (root / path).parent.mkdir(parents=True, exist_ok=True)
            (root / path).write_text(source, encoding="utf-8")

        excluded_headers = [Path(path) / "excluded.h" for path in excluded_dirs]
        excluded_headers.append(unit.with_name("ignored.generated.h"))
        for index, path in enumerate(excluded_headers):
            write(path, f"inline unsigned ignored{index}() {{ {bug} }}\n")
            excluded_unit = path.with_suffix(".cc")
            if path.name != "ignored.generated.h":
                write(excluded_unit, f"unsigned ignored() {{ {bug} }}\n")
            if is_owned(path) or is_owned(excluded_unit):
                raise TidyError(f"Self-test selected excluded file: {path}.")

        write(wrapper, f'#include "{owned}"\n')
        write(owned, "inline unsigned number() { return 1; }\n")
        includes = "".join(f'#include "{path}"\n' for path in [wrapper, *excluded_headers])
        clean = includes + "unsigned check() { return number(); }\n"
        write(unit, clean)
        write(Path("compile_commands.json"), json.dumps([{
            "directory": str(root),
            "file": str(root / unit),
            "arguments": ["clang++", "-std=c++23", "-I", str(root), "-c", str(root / unit)],
        }]))
        headers = owned_headers(root)
        units = compile_units(root, root)
        if choose_units({owned}, root, root, units, headers, incremental=False) != {unit}:
            raise TidyError("Self-test failed to map a transitively included header.")

        missing = Path("compiler/sample/missing.cc")
        backend = Path("compiler/backend/llvm/llvm-translator.cc")
        write(Path("CMakeCache.txt"), "ZOM_ENABLE_LLVM_BACKEND:BOOL=OFF\n")
        if choose_units({backend}, root, root, units, headers, incremental=True):
            raise TidyError("Self-test selected the disabled LLVM backend.")
        for path, incremental, expected in (
            (missing, True, "No compile command"),
            (backend, False, "requires the LLVM-enabled compile database"),
        ):
            try:
                choose_units({path}, root, root, units, headers, incremental=incremental)
            except TidyError as error:
                if expected not in str(error):
                    raise
            else:
                raise TidyError(f"Self-test accepted missing compile command for {path}.")

        base_command = [*command, "-p", str(root)]
        scoped = [*base_command, f"--header-filter={header_filter(root, headers)}"]

        def expect(args: list[str], label: str, check: str | None = None) -> None:
            result = tidy_run(args, root, unit)
            if check is None and result.returncode == 0:
                return
            if check and result.returncode and f"[{check}," in result.stdout:
                return
            raise TidyError(f"Self-test failed for {label}:\n{result.stdout}")

        expect(base_command, "clean unit and excluded headers (root config)")
        expect(scoped, "clean unit and excluded headers (worktree filter)")

        write(owned, f"inline unsigned number() {{ {bug} }}\n")
        expect(base_command, "owned header (root config)", "bugprone-sizeof-expression")
        expect(scoped, "owned header (worktree filter)", "bugprone-sizeof-expression")
        write(owned, "inline unsigned number() { return 1; }\n")

        write(unit, includes + f"unsigned check() {{ {bug} }}\n")
        expect(scoped, "bugprone mutation", "bugprone-sizeof-expression")
        write(unit, includes + """
struct Record {
  Record(const Record&);
  ~Record();
  int read() const;
};

const Record& getRecord();

int read() {
  const Record copy = getRecord();
  return copy.read();
}
""")
        expect(scoped, "performance mutation", "performance-unnecessary-copy-initialization")
    print("clang-tidy self-test passed.")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, epilog=PREPARE_DEBUG)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--check", action="store_true", help="check the incremental Git diff")
    mode.add_argument("--files", nargs="+", type=Path, help="check specific sources or headers")
    mode.add_argument("--self-test", action="store_true", help="exercise the gate with C++ fixtures")
    parser.add_argument("--base", help="base ref for --check; compare its merge base with HEAD")
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build-debug", help="compile database directory")
    parser.add_argument("--clang-tidy", help="clang-tidy executable to use")
    args = parser.parse_args()
    if args.base is not None and not args.check:
        parser.error("--base requires --check")

    try:
        paths = set()
        if args.check:
            paths = changed_paths(ROOT, args.base)
        elif args.files:
            for path in args.files:
                if not path.is_file():
                    raise TidyError(f"File does not exist: {path}")
                paths.add(relative_to_root(path, ROOT))
        paths = {path for path in paths if path.suffix in SOURCE_EXTENSIONS and is_owned(path)}
        if not paths and not args.self_test:
            print("No changed ZOM C++ files to check." if args.check else "No owned ZOM C++ files selected.")
            return 0

        tidy = find_clang_tidy(args.clang_tidy)
        command = [tidy, f"--config-file={ROOT / '.clang-tidy'}"]
        subprocess.run([*command, "--verify-config"], cwd=ROOT, check=True, capture_output=True, text=True)
        if args.self_test:
            self_test(command)
            return 0

        build_dir = args.build_dir.resolve()
        units = compile_units(build_dir, ROOT)
        headers = owned_headers(ROOT)
        selected = choose_units(paths, ROOT, build_dir, units, headers, incremental=args.check)
        if not selected:
            print("No selected translation units are enabled in this build.")
            return 0
        if (build_dir / "CMakeCache.txt").is_file() and not (build_dir / GENERATED_HEADER).is_file():
            raise TidyError(f"Missing build-generated header: {build_dir / GENERATED_HEADER}. {PREPARE_DEBUG}")
        check_units([*command, "-p", str(build_dir)], ROOT, selected, headers)
    except subprocess.CalledProcessError as error:
        print(f"clang-tidy configuration failed:\n{error.stdout}{error.stderr}", file=sys.stderr)
        return 1
    except (TidyError, OSError, ValueError, KeyError, TypeError) as error:
        print(f"clang-tidy check failed: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
