#!/usr/bin/env python3
"""Check standard-library and external-header usage in production C++."""

import argparse
import ast
import re
import subprocess
import sys
from bisect import bisect_right
from pathlib import Path
from tempfile import TemporaryDirectory


ROOT = Path(__file__).resolve().parents[1]
SOURCE_ROOTS = ("compiler", "tools", "runtime")
VENDOR_DIRS = {"third-party", "thirdparty"}
EXCLUDED_DIRS = VENDOR_DIRS | {"generated"}
GENERATED_TABLES = {
    "compiler/identity/text/unicode-normalization-data.cc",
    "compiler/syntax/unicode-data.cc",
}
BUILD_HEADERS = {"query-descriptor-inventory.generated.h"}
FOUNDATIONAL_HEADERS = set("""
    cstdint cstddef climits cerrno cstring cmath cctype cstdlib cstdio new type_traits limits
    stdint.h stddef.h limits.h errno.h string.h math.h ctype.h stdlib.h stdio.h
""".split())
FOUNDATIONAL_SYMBOLS = set("""
    size_t ptrdiff_t nullptr_t max_align_t byte to_integer
    int8_t int16_t int32_t int64_t uint8_t uint16_t uint32_t uint64_t
    int_least8_t int_least16_t int_least32_t int_least64_t
    uint_least8_t uint_least16_t uint_least32_t uint_least64_t
    int_fast8_t int_fast16_t int_fast32_t int_fast64_t
    uint_fast8_t uint_fast16_t uint_fast32_t uint_fast64_t
    intmax_t uintmax_t intptr_t uintptr_t
    decay decay_t enable_if enable_if_t integral_constant bool_constant true_type false_type
    is_same is_same_v is_void is_void_v is_integral is_integral_v
    is_floating_point is_floating_point_v is_enum is_enum_v is_signed is_signed_v
    is_unsigned is_unsigned_v is_trivially_copyable is_trivially_copyable_v
    is_standard_layout is_standard_layout_v
    remove_cv remove_cv_t remove_reference remove_reference_t remove_cvref remove_cvref_t
    underlying_type underlying_type_t conditional conditional_t
    numeric_limits isfinite isinf isnan abs fabs floor ceil round trunc fmod sqrt
    isalpha isalnum isdigit isxdigit isspace islower isupper tolower toupper
    memcmp memcpy memmove memset strcmp strncmp strlen strerror
    getenv abort exit strtol strtoll strtoul strtoull strtod
    FILE fopen fclose fread fwrite fseek ftell fflush fprintf printf snprintf
    fputs puts fgetc fputc perror
    align_val_t bad_alloc bad_array_new_length launder nothrow nothrow_t
""".split())
PRIVATE_TYPES = set("""
    string basic_string wstring u8string u16string u32string
    string_view basic_string_view wstring_view u8string_view u16string_view u32string_view
    vector unique_ptr shared_ptr weak_ptr optional variant map multimap unordered_map
    unordered_multimap set multiset unordered_set unordered_multiset deque list forward_list
    array span any tuple
""".split())

# Each entry contains the external headers and std names still used by that file.
# Remove entries as dependencies disappear. Keep this inventory exact.
FILE_ALLOWLIST: dict[str, tuple[str, str]] = {
    "compiler/artifact/link/invoke-linker.cc": (
        "fcntl.h sys/random.h sys/stat.h unistd.h", ""
    ),
    "compiler/artifact/link/snapshot-tree.cc": (
        "fcntl.h sys/stat.h unistd.h", ""
    ),
    "compiler/artifact/publication/executable-publication.cc": (
        "fcntl.h linux/fs.h sys/stat.h sys/syscall.h unistd.h", ""
    ),
    "compiler/backend/llvm/llvm-translator.cc": (
        """
        llvm/ADT/SmallVector.h llvm/IR/Attributes.h llvm/IR/BasicBlock.h llvm/IR/Constants.h
        llvm/IR/DataLayout.h llvm/IR/DerivedTypes.h llvm/IR/Function.h llvm/IR/GlobalValue.h
        llvm/IR/IRBuilder.h llvm/IR/Instructions.h llvm/IR/LLVMContext.h
        llvm/IR/LegacyPassManager.h llvm/IR/Module.h llvm/IR/Type.h llvm/IR/Verifier.h
        llvm/MC/TargetRegistry.h llvm/Passes/PassBuilder.h llvm/Support/CodeGen.h
        llvm/Support/TargetSelect.h llvm/Support/raw_ostream.h llvm/Target/TargetMachine.h
        llvm/Target/TargetOptions.h llvm/TargetParser/SubtargetFeature.h llvm/TargetParser/Triple.h
        llvm/Transforms/Utils/Mem2Reg.h memory optional string
        """,
        "make_unique nullopt string unique_ptr",
    ),
    "compiler/basic/sort.h": ("algorithm", "sort"),
    "compiler/basic/thread-pool.cc": ("thread", "thread::hardware_concurrency"),
    "compiler/identity/brand.cc": ("atomic", "atomic memory_order_relaxed"),
    "compiler/identity/encode-statistics.cc": ("atomic", "atomic memory_order_relaxed"),
    "compiler/interface/borrow-evidence.h": (
        "atomic", "atomic_bool memory_order_acquire memory_order_release"
    ),
    "compiler/lexer/lexer.cc": ("", "pair"),
    "compiler/lsp/json-parse.cc": ("yyjson.h", ""),
    "compiler/package/archive-reader.cc": ("archive.h archive_entry.h", ""),
    "compiler/package/linux-native-sandbox-platform.cc": (
        """
        fcntl.h linux/filter.h linux/memfd.h linux/sched.h linux/seccomp.h poll.h sched.h signal.h
        sys/mount.h sys/prctl.h sys/resource.h sys/stat.h sys/syscall.h sys/timerfd.h sys/wait.h
        unistd.h
        """,
        "",
    ),
    "compiler/package/linux-native-sandbox.cc": (
        """
        fcntl.h linux/filter.h linux/magic.h linux/openat2.h linux/seccomp.h
        sys/statfs.h sys/syscall.h sys/timerfd.h unistd.h
        """,
        "",
    ),
    "compiler/package/manifest-parser.cc": ("string_view toml++/toml.hpp", "string_view"),
    "compiler/package/sodium-runtime.cc": (
        "sodium/core.h sodium/crypto_hash_sha256.h sodium/crypto_sign_ed25519.h", ""
    ),
    "compiler/package/zstd-decoder.cc": ("zstd.h zstd_errors.h", ""),
    "compiler/query/query-database.cc": (
        "algorithm atomic", "atomic lower_bound memory_order_acquire memory_order_relaxed "
        "memory_order_release sort upper_bound"
    ),
    "compiler/source/manager.cc": ("algorithm functional", "distance less sort unique upper_bound"),
    "compiler/syntax/utils.cc": ("", "pair"),
    "compiler/syntax/utils.h": ("utility", "pair"),
    "compiler/trace/trace.cc": (
        "chrono thread", "chrono::duration_cast chrono::high_resolution_clock::now "
        "chrono::nanoseconds hash this_thread::get_id thread::id"
    ),
    "compiler/type/semantic-type-key.cc": ("algorithm", "sort"),
    "compiler/type/type-substitution.cc": ("algorithm", "lexicographical_compare sort"),
    "compiler/workspace/query/module-graph/materialized-module-graph-query.cc": (
        "algorithm", "sort"
    ),
    "tools/zomc/zomc-emit.cc": ("unistd.h", ""),
    "tools/zomc/zomc-fmt-lsp.cc": ("unistd.h", ""),
    "tools/zomc/zomc-host-target.cc": ("mach-o/dyld.h unistd.h", ""),
    "tools/zomc/zomc-native.cc": ("unistd.h", ""),
}

LINE_SPLICE = re.compile(r"\\[^\S\n]*\n")
LEXICAL_TOKEN = re.compile(
    r"(?P<comment>//[^\n]*|/\*[\s\S]*?\*/)"
    r'|(?<!\w)(?:u8|u|U|L)?R(?P<raw_quote>")'
    r"""|(?<!\w)(?:u8|u|U|L)?'(?:\\[^\n]|[^'\\\n])*'"""
    r'|"(?:\\[^\n]|[^"\\\n])*"'
    # Consume preprocessing numbers so a digit separator cannot start a character literal.
    r"|(?P<number>(?<!\w)(?:[0-9]|\.[0-9])(?:[eEpP][+-]|[\w.]|'[\w])*)"
)
RAW_DELIMITER = re.compile(r'"([^ ()\\\t\v\f\n]{0,16})\(')
INCLUDE_DIRECTIVE = re.compile(r"(?m)^[ \t\v\f]*(?:#|%:)[ \t\v\f]*(?:include(?:_next)?|import)\b")
HEADER_OR_STD_IMPORT = re.compile(
    r'(?m)^[ \t\v\f]*(?:export[ \t\v\f]+)?import\b[ \t\v\f]*'
    r'(?:(?:<(?P<angle>[^>\n]+)>|"(?P<quote>[^"\n]+)")|(?P<std>std(?:\s*\.\s*compat)?))'
    r'[ \t\v\f]*(?:;|\[\[)'
)
HEADER_NAME = re.compile(r'[ \t\v\f]*(?:<(?P<angle>[^>\n]+)>|"(?P<quote>[^"\n]+)")')
CPP_IDENTIFIER = r"[A-Za-z_][A-Za-z_0-9]*"
STD_NAME = re.compile(rf"\bstd\s*::\s*({CPP_IDENTIFIER}(?:\s*::\s*{CPP_IDENTIFIER})*)")
STD_NAMESPACE_ALIAS = re.compile(
    rf"\b(?:using\s+namespace|namespace\s+{CPP_IDENTIFIER}\s*=)\s*(?:::)?\s*std\b"
)


def lexical_views(source: str) -> tuple[str, str, str, list[int]]:
    """Mask comments and literals without losing source locations."""
    splice_ends = []
    splice_offsets = []
    removed = [0]
    for splice in LINE_SPLICE.finditer(source):
        splice_offsets.append(splice.start() - removed[-1])
        splice_ends.append(splice.end())
        removed.append(removed[-1] + len(splice[0]))
    spliced = LINE_SPLICE.sub("", source)

    uncommented = []
    code = []
    offset = 0
    while match := LEXICAL_TOKEN.search(spliced, offset):
        start, end = match.span()
        unchanged = spliced[offset:start]
        uncommented.append(unchanged)
        code.append(unchanged)
        if match["comment"] is not None:
            # A block comment is one preprocessing space even if it spans lines.
            mask = " " * len(match[0])
            uncommented.append(mask)
            code.append(mask)
        elif match["raw_quote"] is not None:
            quote = match.start("raw_quote")
            original_quote = quote + removed[bisect_right(splice_offsets, quote)]
            # C++ restores line splices between a raw literal's quotes.
            delimiter = RAW_DELIMITER.match(source, original_quote)
            if delimiter is not None:
                closing = ")" + delimiter[1] + '"'
                closing_offset = source.find(closing, delimiter.end())
                if closing_offset >= 0:
                    original_end = closing_offset + len(closing)
                    end = original_end - removed[bisect_right(splice_ends, original_end)]
                else:
                    end = len(spliced)
            mask = "@" + " " * (end - start - 1)
            uncommented.append(mask)
            code.append(mask)
        else:
            uncommented.append(match[0])
            code.append(match[0] if match["number"] else "@" + " " * (len(match[0]) - 1))
        offset = end
    tail = spliced[offset:]
    return spliced, "".join(uncommented) + tail, "".join(code) + tail, splice_offsets


def repo_header(root: Path, source_path: Path, name: str) -> bool:
    if name in BUILD_HEADERS:
        return True
    relative = Path(name)
    if relative.is_absolute() or ".." in relative.parts:
        return False
    if name.startswith("zc/"):
        candidate = root / "libraries" / name
        return candidate.is_file() and candidate.resolve().is_relative_to(root / "libraries/zc")
    for candidate in (root / name, source_path.parent / name):
        if not candidate.is_file():
            continue
        resolved = candidate.resolve()
        if not resolved.is_relative_to(root):
            continue
        parts = resolved.relative_to(root).parts
        if parts[0] in SOURCE_ROOTS and not VENDOR_DIRS.intersection(parts):
            return True
    return False


def check_source(root: Path, path: Path, allowed: tuple[str, str]) -> list[str]:
    errors = []
    name = path.relative_to(root).as_posix()
    checked_headers, checked_symbols = (set(items.split()) for items in allowed)
    spliced, uncommented, code, splice_offsets = lexical_views(path.read_text(encoding="utf-8"))

    def report(offset: int, message: str) -> None:
        line = 1 + spliced.count("\n", 0, offset) + bisect_right(splice_offsets, offset)
        errors.append(f"{name}:{line}: {message}")

    seen_headers = set()

    def record_header(offset: int, match: re.Match[str]) -> None:
        header = match["angle"] or match["quote"]
        if header in FOUNDATIONAL_HEADERS or (match["quote"] and repo_header(root, path, header)):
            return
        if header not in checked_headers and header not in seen_headers:
            report(offset, f"header <{header}> is not allowed in this file")
        seen_headers.add(header)

    for directive in INCLUDE_DIRECTIVE.finditer(uncommented):
        include = HEADER_NAME.match(uncommented, directive.end())
        if include is None:
            report(directive.start(), "use a literal header name in include directives")
        else:
            record_header(directive.start(), include)
    for directive in HEADER_OR_STD_IMPORT.finditer(uncommented):
        if directive["std"]:
            report(directive.start(), "standard library module imports are forbidden")
        else:
            record_header(directive.start(), directive)

    seen_symbols = set()
    for reference in STD_NAME.finditer(code):
        symbol = "".join(reference[1].split())
        first = symbol.split("::", 1)[0]
        if symbol in seen_symbols:
            continue
        if path.suffix == ".h" and first in PRIVATE_TYPES:
            report(reference.start(), f"std::{symbol} is forbidden in headers")
        elif first not in FOUNDATIONAL_SYMBOLS and symbol not in checked_symbols:
            report(reference.start(), f"std::{symbol} is not allowed in this file")
        if first not in FOUNDATIONAL_SYMBOLS:
            seen_symbols.add(symbol)
    for alias in STD_NAMESPACE_ALIAS.finditer(code):
        report(alias.start(), "use qualified std:: names instead of namespace aliases or imports")

    errors.extend(
        f"{name}: stale allowlist header <{header}>"
        for header in sorted(checked_headers - seen_headers)
    )
    errors.extend(
        f"{name}: stale allowlist symbol std::{symbol}"
        for symbol in sorted(checked_symbols - seen_symbols)
    )
    return errors


def additions(
    base: dict[str, tuple[str, str]], current: dict[str, tuple[str, str]]
) -> list[str]:
    errors = []
    for path, (headers, symbols) in sorted(current.items()):
        base_headers, base_symbols = base.get(path, ("", ""))
        errors.extend(
            f"{path}: allowlist added header <{header}>"
            for header in sorted(set(headers.split()) - set(base_headers.split()))
        )
        errors.extend(
            f"{path}: allowlist added symbol std::{symbol}"
            for symbol in sorted(set(symbols.split()) - set(base_symbols.split()))
        )
    return errors


def read_base_allowlist(root: Path, base: str) -> dict[str, tuple[str, str]] | None:
    def git(*args: str) -> str:
        result = subprocess.run(
            ["git", "-C", str(root), *args], capture_output=True, text=True, check=False
        )
        if result.returncode:
            raise ValueError(result.stderr.strip() or f"git {args[0]} failed")
        return result.stdout

    revision = git("rev-parse", "--verify", "--end-of-options", base + "^{commit}").strip()
    script = "scripts/check-std-usage.py"
    if not git("ls-tree", "--name-only", revision, "--", script):
        return None
    tree = ast.parse(git("show", f"{revision}:{script}"))
    for item in tree.body:
        if (
            isinstance(item, ast.AnnAssign)
            and isinstance(item.target, ast.Name)
            and item.target.id == "FILE_ALLOWLIST"
        ):
            result = ast.literal_eval(item.value)
            if isinstance(result, dict) and all(
                isinstance(path, str)
                and isinstance(pair, tuple)
                and len(pair) == 2
                and all(isinstance(names, str) for names in pair)
                for path, pair in result.items()
            ):
                return result
            break
    raise ValueError("base script has no literal FILE_ALLOWLIST mapping")


def check(root: Path, allowlist: dict[str, tuple[str, str]] = FILE_ALLOWLIST) -> list[str]:
    root = root.resolve()
    errors = []
    remaining = set(allowlist)
    for directory in SOURCE_ROOTS:
        for path in sorted((root / directory).rglob("*")):
            relative = path.relative_to(root)
            name = relative.as_posix()
            if (
                path.suffix not in {".cc", ".h"}
                or EXCLUDED_DIRS.intersection(relative.parts[:-1])
                or path.stem.endswith(".generated")
                or name in GENERATED_TABLES
                or not path.is_file()
            ):
                continue
            errors.extend(check_source(root, path, allowlist.get(name, ("", ""))))
            remaining.discard(name)
    errors.extend(f"{name}: allowlist entry has no scanned source file" for name in sorted(remaining))
    return errors


def self_test() -> list[str]:
    with TemporaryDirectory(prefix="zom-std-usage-") as directory:
        root = Path(directory)

        def write(path: str, content: str) -> Path:
            file = root / path
            file.parent.mkdir(parents=True, exist_ok=True)
            file.write_text(content, encoding="utf-8")
            return file

        def expect(mutation: str, *diagnostics: str) -> None:
            errors = check(root, allowlist)
            if not diagnostics and errors:
                failures.extend(f"{mutation}: unexpected {error}" for error in errors)
            for diagnostic in diagnostics:
                if not any(diagnostic in error for error in errors):
                    failures.append(f"{mutation}: missing diagnostic {diagnostic}")

        allowed_path = "compiler/adapter.cc"
        allowed_text = "#include <algorithm>\nvoid f(int* p) { std::sort(p, p + 2); }\n"
        write(allowed_path, allowed_text)
        allowlist = {allowed_path: ("algorithm", "sort")}
        for path in (
            "compiler/ast/generated/table.h",
            "compiler/query/inventory.generated.h",
            "compiler/syntax/unicode-data.cc",
            "tools/third-party/adapter.cc",
            "runtime/thirdparty/adapter.cc",
            "libraries/zc/internal.h",
        ):
            write(path, "#include <vector>\nstd::vector<int> ignored;\n")

        write("compiler/local.h", "")
        write("libraries/zc/core/array.h", "")
        clean = write(
            "compiler/clean.cc",
            r'''
#include "compiler/local.h"
#include "local.h"
#include "zc/core/array.h"
#include /* spanning
    lines */ <limits>
/* #include <vector> */ int size = std::numeric_limits<int>::max();
// std::vector<int> ignored; \
std::vector<int> comment_continuation;
const char* escaped = "\"std::optional<int>\"";
auto raw = u8R"raw(
#include <vector>
)ra\
w"
std::string after_false_raw_close;
)raw";
auto line = "word\
std::string";
auto character = '"';
auto number = 1'000 + 'a';
int import = 0;
''',
        )
        failures = []
        expect("clean source and ignored code")

        fresh = write(
            "tools/new.cc", "#include /* multiline\ncomment */ <vector>\nstd /* spacer */ :: string value;\n"
        )
        expect("unlisted source", "tools/new.cc:1: header <vector>", "tools/new.cc:3: std::string")
        fresh.unlink()

        vendor = write("thirdparty/vendor.h", "")
        fresh = write(
            "tools/new.cc",
            f'#include "vector"\n#include "thirdparty/vendor.h"\n#include "../thirdparty/vendor.h"\n'
            f'#include "{vendor.as_posix()}"\n',
        )
        expect(
            "quoted external headers",
            "tools/new.cc:1: header <vector>",
            "tools/new.cc:2: header <thirdparty/vendor.h>",
            "tools/new.cc:3: header <../thirdparty/vendor.h>",
            f"tools/new.cc:4: header <{vendor.as_posix()}>",
        )
        fresh.unlink()

        header = write("runtime/leak.h", "#include <optional>\n::std::optional<int> leak;")
        allowlist["runtime/leak.h"] = ("optional", "optional")
        expect("header leakage even if allowlisted", "runtime/leak.h:2: std::optional is forbidden")
        del allowlist["runtime/leak.h"]
        header.unlink()

        write(allowed_path, allowed_text + "#include <functional>\nusing std::max;\n")
        expect("unknown uses in allowlisted file", "header <functional>", "std::max is not allowed")
        write(allowed_path, "// #include <algorithm>\nconst char* text = \"std::sort\";\n")
        expect("stale items", "stale allowlist header <algorithm>", "stale allowlist symbol std::sort")
        (root / allowed_path).unlink()
        expect("missing source", f"{allowed_path}: allowlist entry has no scanned source file")
        write(allowed_path, allowed_text)

        with clean.open("a", encoding="utf-8") as source:
            source.write("namespace alias = ::std;\nusing namespace std;\n")
            source.write("auto n = 1'000 + std :\\\n: distance(p, q);\n")
            source.write("%:include /* comment */ <sys/stat.h>\n")
            source.write("export import <memory>;\nimport std;\nimport std.compat;\n")
        expect(
            "namespace and platform bypasses",
            "use qualified std:: names",
            "std::distance is not allowed",
            "header <sys/stat.h> is not allowed",
            "header <memory> is not allowed",
            "standard library module imports are forbidden",
        )

        if additions(allowlist, {allowed_path: ("algorithm", "")}):
            failures.append("allowlist ratchet rejected a removal")
        for changed, expected in (
            ({allowed_path: ("functional", "sort")}, ["allowlist added header <functional>"]),
            ({allowed_path: ("", "swap")}, ["allowlist added symbol std::swap"]),
            ({"compiler/other.cc": ("", "sort")}, ["allowlist added symbol std::sort"]),
        ):
            if not all(
                any(message in error for error in additions(allowlist, changed))
                for message in expected
            ):
                failures.append(f"allowlist ratchet missed an added pair in {changed}")
        return failures


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--check", action="store_true")
    mode.add_argument("--self-test", action="store_true")
    parser.add_argument("--base", metavar="REF", help="require the file allowlist to shrink from REF")
    args = parser.parse_args()
    if args.base and not args.check:
        parser.error("--base requires --check")

    errors = self_test() if args.self_test else check(ROOT)
    if args.base:
        try:
            base = read_base_allowlist(ROOT, args.base)
            if base is None:
                print("std usage: base predates the file allowlist")
            else:
                errors.extend(additions(base, FILE_ALLOWLIST))
        except (OSError, SyntaxError, ValueError) as error:
            errors.append(f"std usage: cannot compare with base {args.base}: {error}")
    if errors:
        for error in errors:
            print(error, file=sys.stderr)
        return 1
    check_name = "std usage self-test" if args.self_test else "std usage"
    print(f"{check_name}: passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
