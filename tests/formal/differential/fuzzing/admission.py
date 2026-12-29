"""Manifest-admitted Alive2 fourth-path checks for Stage 2c."""

from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import time
from typing import Any, Optional

_FUZZ_DIR = Path(__file__).resolve().parent
_DIFF_DIR = _FUZZ_DIR.parent
for _path in (str(_DIFF_DIR), str(_FUZZ_DIR)):
    if _path not in sys.path:
        sys.path.insert(0, _path)

import pathsafe  # noqa: E402
import procutil  # noqa: E402

EXPECTED_TARGET = "x86_64-unknown-linux-gnu"
EXPECTED_OPT_LEVELS = ["-O0", "-O2"]
SUMMARY_PATTERNS = {
    "correct": r"(?m)^\s*([0-9]+)\s+correct transformations\s*$",
    "incorrect": r"(?m)^\s*([0-9]+)\s+incorrect transformations\s*$",
    "failed_to_prove": r"(?m)^\s*([0-9]+)\s+failed-to-prove transformations\s*$",
    "alive2_errors": r"(?m)^\s*([0-9]+)\s+Alive2 errors\s*$",
}
TYPE_PATTERN = re.compile(
    r"(?:void|half|bfloat|float|double|x86_fp80|fp128|ppc_fp128|label|metadata|token|ptr|i[0-9]+)(?![A-Za-z0-9_])"
)
ALIVE_OUTPUT_FAILURE_PATTERN = re.compile(
    r"(?im)(?:^ERROR:|\bERROR:|\btimeout\b|timed\s+out|Transformation\s+doesn't\s+verify!)"
)


def _timeout_output(value: Any) -> str:
    if value is None:
        return ""
    if isinstance(value, bytes):
        return value.decode("utf-8", errors="replace")
    return str(value)


def usage() -> None:
    print("usage: run.sh alive2-check --tier tier0|tier1", file=sys.stderr)


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _strip_range(text: str) -> str:
    result = text
    while True:
        index = result.find("range(")
        if index < 0:
            return result
        depth = 0
        end = -1
        for position in range(index + len("range"), len(result)):
            char = result[position]
            if char == "(":
                depth += 1
            elif char == ")":
                depth -= 1
                if depth == 0:
                    end = position
                    break
        if end < 0:
            return result
        result = result[:index] + result[end + 1 :]


def _split_top_level(text: str) -> list[str]:
    if not text.strip():
        return []
    parts: list[str] = []
    current: list[str] = []
    depth = 0
    for char in text:
        if char in "{[<(":
            depth += 1
        elif char in "}]>)":
            depth -= 1
        if char == "," and depth == 0:
            parts.append("".join(current))
            current = []
        else:
            current.append(char)
    if current or text.rstrip().endswith(","):
        parts.append("".join(current))
    return [part.strip() for part in parts if part.strip()]


def _parse_signature(define_line: str) -> tuple[str, tuple[str, ...], str]:
    header = define_line.strip()
    if header.endswith("{"):
        header = header[:-1].rstrip()
    match = re.search(r"@([A-Za-z0-9_.$-]+)\s*\(", header)
    if match is None:
        raise ValueError(f"cannot parse define header: {define_line}")
    name = match.group(1)
    open_index = match.end() - 1
    depth = 0
    close_index = -1
    for position in range(open_index, len(header)):
        char = header[position]
        if char == "(":
            depth += 1
        elif char == ")":
            depth -= 1
            if depth == 0:
                close_index = position
                break
    if close_index < 0:
        raise ValueError(f"unclosed parameter list in define: {define_line}")
    params_text = header[open_index + 1 : close_index]
    params: list[str] = []
    for part in _split_top_level(params_text):
        if part == "...":
            raise ValueError("variadic parameters are not admitted")
        match_type = TYPE_PATTERN.search(part)
        if match_type is None:
            raise ValueError(f"cannot parse parameter type in {name}: {part}")
        params.append(match_type.group(0))
    prefix = header[: match.start()].rstrip()
    if prefix.startswith("define "):
        prefix = prefix[len("define ") :].strip()
    prefix = _strip_range(prefix)
    tokens = [
        token
        for token in re.split(r"\s+", prefix)
        if token
        and token
        not in {
            "internal",
            "private",
            "external",
            "dso_local",
            "dso_preemptable",
            "hidden",
            "protected",
            "linkonce_odr",
            "weak_odr",
            "noundef",
            "signext",
            "zeroext",
            "fastcc",
            "ccc",
        }
    ]
    return_type = tokens[-1] if tokens else ""
    if not return_type or TYPE_PATTERN.fullmatch(return_type) is None:
        raise ValueError(f"missing or invalid return type in define: {define_line}")
    return name, tuple(params), return_type


def parse_module_text(text: str) -> dict[str, Any]:
    lines = text.splitlines()
    for directive, pattern in (
        ("target triple", r'^target triple\s*='),
        ("target datalayout", r'^target datalayout\s*='),
        ("source_filename", r'^source_filename\s*='),
    ):
        if len(re.findall(pattern, text, re.M)) > 1:
            raise ValueError(f"multiple {directive} declarations")
    triple_matches = re.findall(r'^target triple = "([^"]+)"\s*$', text, re.M)
    triple = triple_matches[0] if triple_matches else None
    definitions: dict[str, dict[str, Any]] = {}
    declarations: dict[str, str] = {}
    attribute_lines: list[str] = []
    header_lines: list[str] = []
    metadata_lines: list[str] = []
    index = 0
    while index < len(lines):
        line = lines[index]
        if line.startswith("define "):
            name, params, return_type = _parse_signature(line)
            if name in definitions:
                raise ValueError(f"duplicate define: {name}")
            block = [line]
            index += 1
            closed = False
            while index < len(lines):
                inner = lines[index]
                block.append(inner)
                index += 1
                if inner == "}":
                    closed = True
                    break
            if not closed:
                raise ValueError(f"unterminated define: {name}")
            instruction_count = 0
            for inner in block[1:-1]:
                stripped = inner.strip()
                if not stripped or stripped.startswith(";") or stripped.endswith(":"):
                    continue
                instruction_count += 1
            definitions[name] = {
                "block": block,
                "signature": (return_type, params),
                "lines": len(block),
                "instructions": instruction_count,
                "text": "\n".join(block),
            }
            continue
        if line.startswith("declare "):
            match = re.search(r"@([A-Za-z0-9_.$-]+)\s*\(", line)
            if match is None:
                raise ValueError(f"cannot parse declare: {line}")
            declarations[match.group(1)] = line
        elif line.startswith("attributes #"):
            attribute_lines.append(line)
        elif line.startswith("!"):
            metadata_lines.append(line)
        elif line.startswith("target ") or line.startswith("source_filename") or line.startswith("; ModuleID"):
            header_lines.append(line)
        index += 1
    return {
        "triple": triple,
        "definitions": definitions,
        "declarations": declarations,
        "attributes": attribute_lines,
        "metadata": metadata_lines,
        "header": header_lines,
    }


def _external_symbols(text: str, defined: set[str]) -> set[str]:
    no_comments = "\n".join(line.split(";", 1)[0] for line in text.splitlines())
    symbols: set[str] = set()
    pattern = re.compile(
        r'(?<![A-Za-z0-9_.$-])@(?:"((?:[^"\\]|\\.)*)"|([A-Za-z0-9_.$-]+))'
    )
    for match in pattern.finditer(no_comments):
        symbol = match.group(1) if match.group(1) is not None else match.group(2)
        if symbol not in defined:
            symbols.add(symbol)
    return symbols


def _build_filtered_module(
    module: dict[str, Any],
    admitted_names: list[str],
    tcb_allowlist: dict[str, Any],
) -> str:
    definitions = module["definitions"]
    lines: list[str] = []
    lines.append("; filtered Stage 2c admission module")
    for header_line in module["header"]:
        if header_line.startswith("; ModuleID"):
            continue
        lines.append(header_line)
    lines.append("")
    admitted_text = "\n".join(definitions[name]["text"] for name in admitted_names)
    defined = set(admitted_names)
    external = _external_symbols(admitted_text, defined)
    prefixes = list(tcb_allowlist.get("intrinsic_prefixes", []))
    runtime_symbols = set(tcb_allowlist.get("runtime_symbols", []))
    for symbol in sorted(external):
        allowed = symbol in runtime_symbols or any(symbol.startswith(prefix) for prefix in prefixes)
        if not allowed:
            raise ValueError(f"external symbol @{symbol} is outside the manifest TCB allowlist")
        if symbol in module["declarations"]:
            lines.append(module["declarations"][symbol])
    if external:
        lines.append("")
    for attribute_line in module["attributes"]:
        lines.append(attribute_line)
    if module["attributes"]:
        lines.append("")
    for metadata_line in module["metadata"]:
        lines.append(metadata_line)
    if module["metadata"]:
        lines.append("")
    for name in admitted_names:
        lines.extend(definitions[name]["block"])
        lines.append("")
    return "\n".join(lines).rstrip("\n") + "\n"


def parse_alive2_output(text: str) -> tuple[Optional[dict[str, Any]], Optional[str]]:
    summary_markers = list(re.finditer(r"(?m)^Summary:\s*$", text))
    if len(summary_markers) != 1:
        return None, "missing or ambiguous Summary marker"
    counts: dict[str, int] = {}
    for key, pattern in SUMMARY_PATTERNS.items():
        matches = re.findall(pattern, text)
        if len(matches) != 1:
            return None, f"missing or ambiguous Summary count: {key}"
        counts[key] = int(matches[0])
    pre_summary = text[: summary_markers[0].start()]
    post_summary = text[summary_markers[0].end() :]
    if "Transformation" in post_summary or re.search(r"(?m)^define\s+", post_summary):
        return None, "unexpected transformation output after Summary"
    raw_segments = re.split(r"(?m)^-{40}\s*$", pre_summary)
    functions: list[dict[str, Any]] = []
    seen: set[str] = set()
    for segment in raw_segments:
        if not segment.strip():
            continue
        define_names = re.findall(r"(?m)^define\s+.*?@([A-Za-z0-9_.$-]+)\s*\(", segment)
        if not define_names:
            return None, "transformation segment has no function definition"
        if len(set(define_names)) != 1:
            return None, f"transformation segment mixes functions: {sorted(set(define_names))}"
        name = define_names[0]
        if name in seen:
            return None, f"duplicate transformation output for {name}"
        seen.add(name)
        if "ERROR:" in segment:
            verdict = "error"
        elif "Transformation doesn't verify!" in segment:
            verdict = "incorrect"
        elif "Transformation seems to be correct!" in segment:
            verdict = "correct"
        else:
            verdict = "unknown"
        functions.append({"function": name, "verdict": verdict})
    return {"counts": counts, "functions": functions}, None


def _check_output_dir(output_env: str, repo_root: Path) -> tuple[Optional[Path], int]:
    try:
        output_dir = pathsafe.resolve_output_root(output_env, repo_root)
    except pathsafe.OutputPathError as error:
        print(f"formal-differential-fuzzing: {error}", file=sys.stderr)
        return None, 2
    return output_dir, 0


def _check_zomc() -> tuple[Optional[Path], int]:
    zomc_env = os.environ.get("ZOMC_BIN", "")
    if not zomc_env:
        print("formal-differential-fuzzing: ZOMC_BIN is not set", file=sys.stderr)
        return None, 2
    zomc = Path(zomc_env)
    if not zomc.is_file() or not os.access(zomc, os.X_OK):
        print(f"formal-differential-fuzzing: ZOMC_BIN is not executable: {zomc_env}", file=sys.stderr)
        return None, 2
    try:
        proc = procutil.run_command(
            [str(zomc), "--help"],
            timeout=30,
            text=True,
            encoding="utf-8",
            errors="replace",
        )
    except (OSError, subprocess.TimeoutExpired) as error:
        print(f"formal-differential-fuzzing: ZOMC_BIN --help failed: {error}", file=sys.stderr)
        return None, 2
    if proc.returncode != 0 or "compile" not in (proc.stdout + proc.stderr):
        print("formal-differential-fuzzing: ZOMC_BIN is not a usable zomc compiler", file=sys.stderr)
        return None, 2
    return zomc, 0


def _check_alive_tv() -> tuple[Optional[Path], Optional[str], int]:
    alive_env = os.environ.get("ALIVE_TV_BIN", "")
    if not alive_env:
        print("formal-differential-fuzzing: ALIVE_TV_BIN is not set", file=sys.stderr)
        return None, None, 2
    alive_tv = Path(alive_env)
    if not alive_tv.is_file():
        print(f"formal-differential-fuzzing: ALIVE_TV_BIN does not exist: {alive_env}", file=sys.stderr)
        return None, None, 2
    if not os.access(alive_tv, os.X_OK):
        print(
            f"formal-differential-fuzzing: ALIVE_TV_BIN is not executable: {alive_env}",
            file=sys.stderr,
        )
        return None, None, 2
    try:
        proc = procutil.run_command(
            [str(alive_tv), "--version"],
            timeout=30,
            text=True,
            encoding="utf-8",
            errors="replace",
        )
    except (OSError, subprocess.TimeoutExpired) as error:
        print(f"formal-differential-fuzzing: ALIVE_TV_BIN --version failed: {error}", file=sys.stderr)
        return None, None, 2
    version_output = (proc.stdout + proc.stderr).strip()
    if proc.returncode != 0 or not version_output:
        print("formal-differential-fuzzing: ALIVE_TV_BIN is not a usable alive-tv binary", file=sys.stderr)
        return None, None, 2
    return alive_tv, version_output, 0


def load_admission_config(manifest_path: Path, tier: str) -> Optional[dict[str, Any]]:
    try:
        data = json.loads(manifest_path.read_bytes().decode("ascii"))
    except Exception as error:
        print(f"formal-differential-fuzzing: cannot read manifest: {error}", file=sys.stderr)
        return None
    bundles = data.get("fuzz_bundles")
    if not isinstance(bundles, list) or not bundles:
        print("formal-differential-fuzzing: manifest lacks fuzz_bundles", file=sys.stderr)
        return None
    bundle = bundles[0]
    admission = bundle.get("alive2_admission", {})
    config = admission.get(tier)
    if not isinstance(config, dict):
        print(f"formal-differential-fuzzing: manifest lacks {tier} admission config", file=sys.stderr)
        return None
    return config


def run_alive2_check(script_dir: Path, repo_root: Path, tier: str) -> int:
    if tier not in ("tier0", "tier1"):
        print("formal-differential-fuzzing: --tier must be tier0 or tier1", file=sys.stderr)
        return 2
    from manifest_check import verify_manifest  # noqa: E402

    manifest_rc = verify_manifest(script_dir, repo_root)
    if manifest_rc != 0:
        return 2
    manifest_path = repo_root / "tests" / "formal" / "assurance-manifest.json"
    config = load_admission_config(manifest_path, tier)
    if config is None:
        return 2
    zomc, zomc_rc = _check_zomc()
    if zomc_rc != 0 or zomc is None:
        return 2
    alive_tv, alive_version, alive_rc = _check_alive_tv()
    if alive_rc != 0 or alive_tv is None:
        return 2
    output_dir, output_rc = _check_output_dir(
        os.environ.get("ZOM_FORMAL_OUTPUT_DIR", ""), repo_root
    )
    if output_rc != 0 or output_dir is None:
        return 2
    try:
        safe = pathsafe.SafeOutput(output_dir, repo_root)
    except pathsafe.OutputPathError as error:
        print(f"formal-differential-fuzzing: {error}", file=sys.stderr)
        return 2
    started = time.time()
    source_name = config.get("source")
    if not isinstance(source_name, str):
        print("formal-differential-fuzzing: admission source missing from manifest", file=sys.stderr)
        return 2
    admission_source = script_dir / "admission" / source_name
    if not admission_source.is_file():
        print(
            f"formal-differential-fuzzing: admission source missing: {admission_source}",
            file=sys.stderr,
        )
        return 2
    source_text = admission_source.read_bytes()
    try:
        source_text.decode("ascii")
    except UnicodeDecodeError:
        print("formal-differential-fuzzing: admission source is not ASCII", file=sys.stderr)
        return 2
    entries = config.get("entries", [])
    excluded = config.get("excluded_functions", [])
    if not isinstance(entries, list) or not entries:
        print("formal-differential-fuzzing: admission entries are empty", file=sys.stderr)
        return 2
    admitted_names = [entry.get("function") for entry in entries]
    if any(not isinstance(name, str) or not name for name in admitted_names):
        print("formal-differential-fuzzing: invalid admission function entry", file=sys.stderr)
        return 2
    if len(set(admitted_names)) != len(admitted_names):
        print("formal-differential-fuzzing: duplicate admission function entry", file=sys.stderr)
        return 2
    if not isinstance(excluded, list) or any(not isinstance(name, str) for name in excluded):
        print("formal-differential-fuzzing: invalid excluded_functions list", file=sys.stderr)
        return 2
    if set(admitted_names) & set(excluded):
        print("formal-differential-fuzzing: admitted and excluded functions overlap", file=sys.stderr)
        return 2
    excluded_probe = config.get("excluded_probe")
    if (
        not isinstance(excluded_probe, dict)
        or set(excluded_probe.keys()) != {"function", "source", "reason"}
        or excluded_probe.get("function") not in excluded
        or excluded_probe.get("source") != "excluded_probe"
        or not isinstance(excluded_probe.get("reason"), str)
        or "excluded_probe" not in excluded_probe.get("reason", "")
        or "negative control" not in excluded_probe.get("reason", "").lower()
    ):
        print(
            "formal-differential-fuzzing: invalid excluded_probe negative-control record",
            file=sys.stderr,
        )
        return 2
    package_root = output_dir / "work" / f"alive2-{tier}" / "package"
    source_dir = package_root / "src"
    logs_dir = output_dir / "logs"
    try:
        safe.ensure_dir(source_dir)
        safe.ensure_dir(logs_dir)
        safe.write_bytes(source_dir / "main.zom", source_text)
        safe.write_text(
            package_root / "Zom.toml",
            '[package]\nname = "fuzzadmission"\nversion = "0.1.0"\nedition = "2026"\n\n'
            '[[bin]]\nname = "fuzzadmission"\npath = "src/main.zom"\n',
        )
    except pathsafe.OutputPathError as error:
        print(f"formal-differential-fuzzing: {error}", file=sys.stderr)
        return 2
    target_triple = config.get("target_triple")
    if target_triple != EXPECTED_TARGET:
        print("formal-differential-fuzzing: admission target triple mismatch", file=sys.stderr)
        return 2
    opt_levels = config.get("opt_levels", [])
    if opt_levels != EXPECTED_OPT_LEVELS:
        print("formal-differential-fuzzing: admission opt levels must be -O0 and -O2", file=sys.stderr)
        return 2
    allowlist = config.get("tcb_allowlist", {})
    if not isinstance(allowlist, dict):
        print("formal-differential-fuzzing: admission allowlist missing", file=sys.stderr)
        return 2
    prefixes = allowlist.get("intrinsic_prefixes", [])
    runtime_symbols = allowlist.get("runtime_symbols", [])
    if prefixes != ["llvm."]:
        print("formal-differential-fuzzing: invalid intrinsic allowlist", file=sys.stderr)
        return 2
    if runtime_symbols != ["__zom_panic"]:
        print("formal-differential-fuzzing: invalid runtime symbol allowlist", file=sys.stderr)
        return 2
    max_lines = config.get("max_function_lines")
    max_instructions = config.get("max_function_instructions")
    smt_timeout = config.get("smt_timeout_ms")
    process_timeout = config.get("process_timeout_seconds")
    for label, value in (
        ("max_function_lines", max_lines),
        ("max_function_instructions", max_instructions),
        ("smt_timeout_ms", smt_timeout),
        ("process_timeout_seconds", process_timeout),
    ):
        if not isinstance(value, int) or isinstance(value, bool) or value <= 0:
            print(f"formal-differential-fuzzing: invalid admission bound {label}", file=sys.stderr)
            return 2

    errors: list[str] = []
    full_modules: dict[str, dict[str, Any]] = {}
    filtered_paths: dict[str, Path] = {}
    compile_records: dict[str, dict[str, Any]] = {}
    for opt in opt_levels:
        ll_path = output_dir / "work" / f"alive2-{tier}" / f"module{opt}.ll"
        log_path = logs_dir / f"alive2-admission-{tier}-compile{opt}.log"
        try:
            safe.require_file(package_root / "Zom.toml")
            safe.ensure_dir(logs_dir)
            safe.ensure_file(ll_path)
            safe.ensure_file(log_path)
        except pathsafe.OutputPathError as error:
            errors.append(f"{opt}: {error}")
            continue
        command = [
            str(zomc),
            "compile",
            "--manifest-path",
            str(package_root / "Zom.toml"),
            "--package",
            "fuzzadmission",
            "--bin",
            "fuzzadmission",
            "--emit=llvm-ir",
            opt,
            "-o",
            str(ll_path),
        ]
        try:
            proc = procutil.run_command(
                command,
                cwd=str(package_root),
                timeout=120,
                text=True,
                encoding="utf-8",
                errors="replace",
            )
        except subprocess.TimeoutExpired as error:
            try:
                safe.write_text(
                    log_path,
                    _timeout_output(error.stdout)
                    + _timeout_output(error.stderr),
                    errors="replace",
                )
            except pathsafe.OutputPathError as path_error:
                errors.append(f"{opt}: {path_error}")
                continue
            errors.append(f"{opt}: compile invocation timed out")
            continue
        except OSError as error:
            errors.append(f"{opt}: compile invocation failed: {error}")
            continue
        try:
            safe.write_text(log_path, proc.stdout + proc.stderr, errors="replace")
        except pathsafe.OutputPathError as error:
            errors.append(f"{opt}: {error}")
            continue
        if proc.returncode != 0:
            errors.append(f"{opt}: zomc compile exited {proc.returncode}")
            continue
        try:
            ll_path = safe.require_file(ll_path)
            text = safe.read_text(ll_path, encoding="ascii", errors="strict")
            module = parse_module_text(text)
        except (pathsafe.OutputPathError, UnicodeDecodeError, ValueError) as error:
            errors.append(f"{opt}: IR parse failed: {error}")
            continue
        if module["triple"] != target_triple:
            errors.append(
                f"{opt}: target triple {module['triple']} does not match {target_triple}"
            )
        full_names = set(module["definitions"].keys())
        expected_full = set(admitted_names) | set(excluded)
        if full_names != expected_full:
            errors.append(
                f"{opt}: module function set differs from manifest admission set "
                f"(missing={sorted(expected_full - full_names)}, extra={sorted(full_names - expected_full)})"
            )
        for name in admitted_names:
            definition = module["definitions"].get(name)
            if definition is None:
                errors.append(f"{opt}: admitted function {name} is missing")
                continue
            if definition["lines"] > max_lines:
                errors.append(
                    f"{opt}: admitted function {name} has {definition['lines']} lines above {max_lines}"
                )
            if definition["instructions"] > max_instructions:
                errors.append(
                    f"{opt}: admitted function {name} has {definition['instructions']} instructions above {max_instructions}"
                )
        full_modules[opt] = module
        try:
            ll_bytes = safe.read_bytes(ll_path)
        except pathsafe.OutputPathError as error:
            errors.append(f"{opt}: {error}")
            continue
        compile_records[opt] = {
            "sha256": sha256_bytes(ll_bytes),
            "functions": len(module["definitions"]),
        }

    if len(full_modules) == 2 and not errors:
        base_signatures = {
            name: full_modules["-O0"]["definitions"][name]["signature"]
            for name in admitted_names
        }
        for name in admitted_names:
            other = full_modules["-O2"]["definitions"][name]["signature"]
            if other != base_signatures[name]:
                errors.append(f"signature mismatch for {name} between -O0 and -O2")
        for opt in opt_levels:
            try:
                filtered_text = _build_filtered_module(
                    full_modules[opt], admitted_names, allowlist
                )
            except ValueError as error:
                errors.append(f"{opt}: {error}")
                continue
            filtered_path = output_dir / "work" / f"alive2-{tier}" / f"filtered{opt}.ll"
            try:
                safe.ensure_file(filtered_path)
                safe.write_text(filtered_path, filtered_text)
            except pathsafe.OutputPathError as error:
                errors.append(f"{opt}: {error}")
                continue
            filtered_paths[opt] = filtered_path
            try:
                filtered_module = parse_module_text(filtered_text)
            except ValueError as error:
                errors.append(f"{opt}: filtered module parse failed: {error}")
                continue
            if set(filtered_module["definitions"].keys()) != set(admitted_names):
                errors.append(f"{opt}: filtered module function set is not exact")
            if filtered_module["triple"] != target_triple:
                errors.append(f"{opt}: filtered module target triple mismatch")
            for excluded_name in excluded:
                if excluded_name in filtered_text:
                    errors.append(
                        f"{opt}: filtered module references excluded function {excluded_name}"
                    )
            external = _external_symbols(
                filtered_text, set(filtered_module["definitions"].keys())
            )
            for symbol in sorted(external):
                allowed = symbol in set(runtime_symbols) or any(
                    symbol.startswith(prefix) for prefix in prefixes
                )
                if not allowed:
                    errors.append(f"{opt}: filtered external symbol @{symbol} not allowlisted")
            compile_records[opt]["filtered_sha256"] = sha256_bytes(filtered_text.encode("ascii"))
            compile_records[opt]["filtered_functions"] = len(filtered_module["definitions"])

    summary_counts = None
    per_function: list[dict[str, Any]] = []
    alive_log_name = f"alive2-admission-{tier}-alive2.log"
    alive_log_path: Optional[Path] = None
    if not errors:
        try:
            alive_log_path = safe.ensure_file(output_dir / "logs" / alive_log_name)
        except pathsafe.OutputPathError as error:
            errors.append(str(error))
    if errors:
        status = "failed"
        print(
            f"formal-differential-fuzzing: alive2-check {tier}: " + "; ".join(errors),
            file=sys.stderr,
        )
    else:
        command = [
            str(alive_tv),
            "--always-verify",
            f"--smt-to={smt_timeout}",
            str(filtered_paths["-O0"]),
            str(filtered_paths["-O2"]),
        ]
        alive_output = ""
        alive_rc: Optional[int] = None
        timed_out = False
        try:
            proc = procutil.run_command(
                command,
                timeout=process_timeout,
                text=True,
                encoding="utf-8",
                errors="replace",
            )
            alive_output = proc.stdout + proc.stderr
            alive_rc = proc.returncode
        except subprocess.TimeoutExpired as error:
            alive_output = _timeout_output(error.stdout) + _timeout_output(error.stderr)
            timed_out = True
        except OSError as error:
            alive_output = f"alive-tv invocation failed: {error}"
        write_error: Optional[str] = None
        try:
            safe.write_text(alive_log_path, alive_output, errors="replace")
        except pathsafe.OutputPathError as error:
            write_error = str(error)
        if write_error is not None:
            errors.append(write_error)
        elif timed_out:
            errors.append("alive-tv process timeout")
        elif alive_rc != 0:
            errors.append(f"alive-tv exit code {alive_rc}")
        else:
            parsed, parse_error = parse_alive2_output(alive_output)
            if parse_error is not None or parsed is None:
                errors.append(parse_error or "alive2 output parse failure")
            else:
                summary_counts = parsed["counts"]
                per_function = sorted(parsed["functions"], key=lambda item: item["function"])
                verified_names = {item["function"] for item in per_function}
                if verified_names != set(admitted_names):
                    errors.append("verified function set does not match manifest entries")
                if len(per_function) != len(admitted_names):
                    errors.append("verified function count does not match manifest entries")
                if parsed["counts"]["incorrect"] != 0:
                    errors.append("incorrect transformations reported")
                if parsed["counts"]["failed_to_prove"] != 0:
                    errors.append("failed-to-prove transformations reported")
                if parsed["counts"]["alive2_errors"] != 0:
                    errors.append("Alive2 errors reported")
                if parsed["counts"]["correct"] != len(admitted_names):
                    errors.append("Summary correct count does not equal admitted function count")
                if parsed["counts"]["correct"] <= 0:
                    errors.append("Summary correct count is zero")
                if any(item["verdict"] != "correct" for item in per_function):
                    errors.append("per-function verdict is not correct")
                if ALIVE_OUTPUT_FAILURE_PATTERN.search(alive_output):
                    errors.append("Alive2 output reports Timeout or ERROR")
        status = "failed" if errors else "passed"

    receipt = {
        "contract": "zom-assurance-alive2-admission",
        "status": status,
        "tier": tier,
        "layer": "Layer 3a",
        "stage": "Stage 2c",
        "duration_seconds": round(time.time() - started, 3),
        "target_triple": target_triple,
        "manifest_entries": [
            {"function": entry.get("function"), "source": entry.get("source")}
            for entry in entries
        ],
        "excluded_functions": excluded,
        "excluded_probe": {
            "function": excluded_probe["function"],
            "source": excluded_probe["source"],
            "reason": excluded_probe["reason"],
        },
        "excluded_reasons": {excluded_probe["function"]: excluded_probe["reason"]},
        "bounds": {
            "max_function_lines": max_lines,
            "max_function_instructions": max_instructions,
            "smt_timeout_ms": smt_timeout,
            "process_timeout_seconds": process_timeout,
        },
        "tools": {
            "alive_tv": {
                "binary": str(alive_tv),
                "version": alive_version,
                "sha256": sha256_bytes(alive_tv.read_bytes()),
            },
            "zomc": {
                "binary": str(zomc),
                "sha256": sha256_bytes(zomc.read_bytes()),
            },
        },
        "compile": compile_records,
        "alive2_log": f"logs/{alive_log_name}",
        "summary_counts": summary_counts,
        "per_function_verdicts": per_function,
        "errors": errors,
    }
    try:
        receipt_path = safe.write_text_atomic(
            output_dir / f"assurance-alive2-{tier}.json",
            json.dumps(receipt, indent=2, sort_keys=True, ensure_ascii=True) + "\n",
        )
    except pathsafe.OutputPathError as error:
        print(f"formal-differential-fuzzing: {error}", file=sys.stderr)
        return 2
    print(f"receipt: {receipt_path}")
    if errors:
        print(
            f"formal-differential-fuzzing: alive2-check {tier} FAILED: " + "; ".join(errors),
            file=sys.stderr,
        )
        return 1
    print(
        f"formal-differential-fuzzing: alive2-check {tier} passed "
        f"(admitted={len(admitted_names)}, excluded={len(excluded)}, "
        f"correct={summary_counts['correct']}, incorrect={summary_counts['incorrect']}, "
        f"failed-to-prove={summary_counts['failed_to_prove']}, "
        f"alive2-errors={summary_counts['alive2_errors']})"
    )
    return 0
