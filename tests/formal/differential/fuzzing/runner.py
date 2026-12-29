"""Stage 2c differential fuzzing runner and CLI for RFC 0071 Track A Layer 3b."""

from __future__ import annotations

import concurrent.futures
import json
import math
import os
from pathlib import Path
import re
import selectors
import shutil
import subprocess
import sys
import threading
import time
from typing import Any, Optional

_FUZZ_DIR = Path(__file__).resolve().parent
_DIFF_DIR = _FUZZ_DIR.parent
for _path in (str(_DIFF_DIR), str(_FUZZ_DIR)):
    if _path not in sys.path:
        sys.path.insert(0, _path)

import admission  # noqa: E402
import generator  # noqa: E402
from interpreter import built_mir, coverage, machine, oracle  # noqa: E402
from interpreter.events import Outcome  # noqa: E402
from interpreter.memory import (  # noqa: E402
    BoundExhausted,
    ModelError,
    TrapUB,
    UnsupportedModel,
)
from manifest_check import verify_manifest  # noqa: E402
import minimize  # noqa: E402
import pathsafe  # noqa: E402
import procutil  # noqa: E402
import replay  # noqa: E402

PANIC_STDERR_PATTERN = re.compile(
    r"^zom: panic: forced-unwrap: main\.zom:[0-9]+:[0-9]+: "
    r"residual = <panic payload unavailable>\n$"
)
_PRINT_LOCK = threading.Lock()


def log(message: str, error: bool = False) -> None:
    with _PRINT_LOCK:
        print(message, file=sys.stderr if error else sys.stdout, flush=True)


def usage() -> None:
    print(
        "usage: run.sh list | verify-manifest | "
        "run --tier tier0|tier1 [--seed-count N] [--wall-budget-seconds S] "
        "[--workers W] [--mutation] | replay | minimize --seed S --mutation ID | "
        "alive2-check --tier tier0|tier1",
        file=sys.stderr,
    )


def sha256_file(path: Path) -> str:
    import hashlib

    return hashlib.sha256(path.read_bytes()).hexdigest()


def load_manifest_data(repo_root: Path) -> dict[str, Any]:
    manifest_path = repo_root / "tests" / "formal" / "assurance-manifest.json"
    return json.loads(manifest_path.read_bytes().decode("ascii"))


def load_bundle(repo_root: Path) -> dict[str, Any]:
    data = load_manifest_data(repo_root)
    return data["fuzz_bundles"][0]


def load_catalog(script_dir: Path) -> dict[str, Any]:
    return json.loads((script_dir / "seed-catalog.json").read_bytes().decode("ascii"))


def catalog_entries_by_seed(catalog: dict[str, Any]) -> dict[int, dict[str, Any]]:
    return {entry["seed"]: entry for entry in catalog["entries"]}


def load_contract(script_dir: Path, name: str, errors: list[str]) -> Optional[dict[str, Any]]:
    path = script_dir / "coverage-contracts" / name
    try:
        data = json.loads(path.read_bytes().decode("ascii"))
    except Exception as error:
        errors.append(f"coverage contract unavailable: {name}: {error}")
        return None
    return data


def load_mutations(script_dir: Path) -> dict[str, dict[str, Any]]:
    specs: dict[str, dict[str, Any]] = {}
    for path in sorted((script_dir / "mutations").glob("*.json")):
        spec = json.loads(path.read_bytes().decode("ascii"))
        spec["_filename"] = path.name
        specs[spec["id"]] = spec
    return specs


def load_regressions(script_dir: Path) -> list[dict[str, Any]]:
    records: list[dict[str, Any]] = []
    for path in sorted((script_dir / "regression").glob("*.json")):
        metadata = json.loads(path.read_bytes().decode("ascii"))
        metadata["_metadata_path"] = str(path)
        records.append(metadata)
    return records


def _parse_number(text: str) -> Optional[float]:
    if re.fullmatch(r"[0-9]+(?:\.[0-9]+)?", text) is None:
        return None
    try:
        value = float(text)
    except ValueError:
        return None
    if not math.isfinite(value) or value < 0:
        return None
    return value


def _parse_positive_int(text: str) -> Optional[int]:
    if re.fullmatch(r"[0-9]+", text) is None:
        return None
    value = int(text)
    if value <= 0:
        return None
    return value


def _check_zomc() -> tuple[Optional[Path], Optional[str], int]:
    zomc_env = os.environ.get("ZOMC_BIN", "")
    if not zomc_env:
        log("formal-differential-fuzzing: ZOMC_BIN is not set", error=True)
        return None, None, 2
    zomc = Path(zomc_env)
    if not zomc.is_file() or not os.access(zomc, os.X_OK):
        log(f"formal-differential-fuzzing: ZOMC_BIN is not executable: {zomc_env}", error=True)
        return None, None, 2
    try:
        help_proc = procutil.run_command(
            [str(zomc), "--help"],
            timeout=30,
            text=True,
            encoding="utf-8",
            errors="replace",
        )
    except (OSError, subprocess.TimeoutExpired) as error:
        log(f"formal-differential-fuzzing: ZOMC_BIN --help failed: {error}", error=True)
        return None, None, 2
    if help_proc.returncode != 0 or "compile" not in (help_proc.stdout + help_proc.stderr):
        log("formal-differential-fuzzing: ZOMC_BIN is not a usable zomc compiler", error=True)
        return None, None, 2
    try:
        version_proc = procutil.run_command(
            [str(zomc), "--version"],
            timeout=30,
            text=True,
            encoding="utf-8",
            errors="replace",
        )
        version = (version_proc.stdout + version_proc.stderr).strip()
    except (OSError, subprocess.TimeoutExpired):
        version = ""
    return zomc, version, 0


def _check_runtime_assets() -> tuple[Optional[Path], Optional[Path], Optional[Path], int]:
    asset_env = os.environ.get("ZOM_RUNTIME_ASSET_DIR", "")
    if not asset_env.strip():
        log("formal-differential-fuzzing: ZOM_RUNTIME_ASSET_DIR is not set", error=True)
        return None, None, None, 2
    asset_dir = Path(os.path.realpath(os.path.abspath(asset_env)))
    if not asset_dir.is_dir():
        log(f"formal-differential-fuzzing: runtime asset directory is missing: {asset_dir}", error=True)
        return None, None, None, 2
    entry_obj = asset_dir / "entry.o"
    runtime_archive = asset_dir / "libruntime.a"
    for asset, label in ((entry_obj, "entry.o"), (runtime_archive, "libruntime.a")):
        if not asset.is_file() or asset.stat().st_size == 0:
            log(
                f"formal-differential-fuzzing: runtime asset is missing or empty: {label}",
                error=True,
            )
            return None, None, None, 2
    return entry_obj, runtime_archive, asset_dir, 0


def _check_cc() -> tuple[Optional[Path], Optional[str], int]:
    cc_env = os.environ.get("CC", "") or "cc"
    resolved = shutil.which(cc_env) or cc_env
    cc_path = Path(resolved)
    if not cc_path.is_file() or not os.access(cc_path, os.X_OK):
        log("formal-differential-fuzzing: C compiler cc is unavailable", error=True)
        return None, None, 2
    try:
        proc = procutil.run_command(
            [str(cc_path), "--version"],
            timeout=30,
            text=True,
            encoding="utf-8",
            errors="replace",
        )
    except (OSError, subprocess.TimeoutExpired) as error:
        log(f"formal-differential-fuzzing: cc --version failed: {error}", error=True)
        return None, None, 2
    lines = (proc.stdout + proc.stderr).strip().splitlines()
    return cc_path, lines[0] if lines else "", 0


def _check_output_dir(repo_root: Path) -> tuple[Optional[Path], int]:
    try:
        output_dir = pathsafe.resolve_output_root(
            os.environ.get("ZOM_FORMAL_OUTPUT_DIR", ""), repo_root
        )
    except pathsafe.OutputPathError as error:
        log(f"formal-differential-fuzzing: {error}", error=True)
        return None, 2
    return output_dir, 0


def check_tools_for_run(repo_root: Path) -> tuple[Optional[dict[str, Any]], int]:
    zomc, zomc_version, zomc_rc = _check_zomc()
    if zomc_rc != 0 or zomc is None:
        return None, 2
    entry_obj, runtime_archive, asset_dir, asset_rc = _check_runtime_assets()
    if asset_rc != 0 or entry_obj is None or runtime_archive is None:
        return None, 2
    cc_path, cc_version, cc_rc = _check_cc()
    if cc_rc != 0 or cc_path is None:
        return None, 2
    output_dir, output_rc = _check_output_dir(repo_root)
    if output_rc != 0 or output_dir is None:
        return None, 2
    try:
        safe_output = pathsafe.SafeOutput(output_dir, repo_root)
    except pathsafe.OutputPathError as error:
        log(f"formal-differential-fuzzing: {error}", error=True)
        return None, 2
    official_decoder = repo_root / "tests" / "tools" / "decode-built-mir.py"
    if not official_decoder.is_file():
        log(f"formal-differential-fuzzing: official decoder is missing: {official_decoder}", error=True)
        return None, 2
    tools = {
        "zomc": zomc,
        "zomc_version": zomc_version,
        "entry_obj": entry_obj,
        "runtime_archive": runtime_archive,
        "asset_dir": asset_dir,
        "cc": cc_path,
        "cc_version": cc_version,
        "official_decoder": official_decoder,
        "output_dir": output_dir,
        "safe_output": safe_output,
    }
    return tools, 0


def check_tools_for_minimize(repo_root: Path) -> tuple[Optional[dict[str, Any]], int]:
    zomc, zomc_version, zomc_rc = _check_zomc()
    if zomc_rc != 0 or zomc is None:
        return None, 2
    entry_obj, runtime_archive, asset_dir, asset_rc = _check_runtime_assets()
    if asset_rc != 0 or entry_obj is None or runtime_archive is None:
        return None, 2
    cc_path, cc_version, cc_rc = _check_cc()
    if cc_rc != 0 or cc_path is None:
        return None, 2
    output_dir, output_rc = _check_output_dir(repo_root)
    if output_rc != 0 or output_dir is None:
        return None, 2
    try:
        safe_output = pathsafe.SafeOutput(output_dir, repo_root)
    except pathsafe.OutputPathError as error:
        log(f"formal-differential-fuzzing: {error}", error=True)
        return None, 2
    official_decoder = repo_root / "tests" / "tools" / "decode-built-mir.py"
    if not official_decoder.is_file():
        log(f"formal-differential-fuzzing: official decoder is missing: {official_decoder}", error=True)
        return None, 2
    return (
        {
            "zomc": zomc,
            "zomc_version": zomc_version,
            "entry_obj": entry_obj,
            "runtime_archive": runtime_archive,
            "asset_dir": asset_dir,
            "cc": cc_path,
            "cc_version": cc_version,
            "official_decoder": official_decoder,
            "output_dir": output_dir,
            "safe_output": safe_output,
        },
        0,
    )


def run_process(
    command: list[str],
    cwd: Path,
    timeout: float,
    extra_env: Optional[dict[str, str]] = None,
) -> subprocess.CompletedProcess[bytes] | str:
    try:
        return procutil.run_command(
            command,
            cwd=str(cwd),
            timeout=timeout,
            extra_env=extra_env,
        )
    except subprocess.TimeoutExpired:
        return "process timeout"
    except OSError as error:
        return f"process invocation failed: {error}"


def _remaining_timeout(deadline: float, nominal: float) -> Optional[float]:
    remaining = deadline - time.monotonic()
    if remaining <= 0:
        return None
    return max(0.5, min(nominal, remaining))


def run_native_bounded(
    executable: Path, timeout: float, max_output_bytes: int
) -> tuple[Optional[Outcome], Optional[str]]:
    env = os.environ.copy()
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    try:
        proc = subprocess.Popen(
            [str(executable)],
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            env=env,
            start_new_session=True,
        )
    except OSError as error:
        return None, f"run failed: {error}"
    if proc.stdout is None or proc.stderr is None:
        procutil.terminate_process_group(proc)
        return None, "run failed: missing output pipe"
    os.set_blocking(proc.stdout.fileno(), False)
    os.set_blocking(proc.stderr.fileno(), False)
    selector = selectors.DefaultSelector()
    selector.register(proc.stdout, selectors.EVENT_READ, "stdout")
    selector.register(proc.stderr, selectors.EVENT_READ, "stderr")
    buffers = {"stdout": bytearray(), "stderr": bytearray()}
    deadline = time.monotonic() + timeout
    timed_out = False
    try:
        while selector.get_map():
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                timed_out = True
                break
            events = selector.select(remaining)
            for key, _ in events:
                stream = key.fileobj
                try:
                    chunk = os.read(key.fd, 4096)
                except BlockingIOError:
                    continue
                except OSError:
                    chunk = b""
                if not chunk:
                    selector.unregister(stream)
                    stream.close()
                    continue
                buffers[key.data].extend(chunk)
                if len(buffers["stdout"]) + len(buffers["stderr"]) > max_output_bytes:
                    raise BoundExhausted("native-output-limit")
        if timed_out:
            return None, "native run timeout"
        remaining = max(0.0, deadline - time.monotonic())
        try:
            returncode = proc.wait(timeout=remaining)
        except subprocess.TimeoutExpired:
            return None, "native run timeout"
        stdout = bytes(buffers["stdout"]).decode("utf-8", errors="replace")
        stderr = bytes(buffers["stderr"]).decode("utf-8", errors="replace")
        if returncode < 0:
            return Outcome(False, None, -returncode, stdout, stderr), None
        return Outcome(True, returncode, None, stdout, stderr), None
    finally:
        for key in list(selector.get_map().values()):
            try:
                selector.unregister(key.fileobj)
            except Exception:
                pass
        selector.close()
        if proc.poll() is None:
            procutil.terminate_process_group(proc)
        for stream in (proc.stdout, proc.stderr):
            if stream is not None and not stream.closed:
                stream.close()


def validate_outcome_mode(outcome: Outcome, expected_mode: str, label: str) -> list[str]:
    errors: list[str] = []
    if not outcome.exited or outcome.exit_code is None:
        errors.append(f"{label} did not exit normally")
        return errors
    if outcome.signal is not None:
        errors.append(f"{label} terminated by signal {outcome.signal}")
        return errors
    if expected_mode == "normal":
        if not (0 <= outcome.exit_code <= 125) or outcome.exit_code == 101:
            errors.append(f"{label} normal exit code {outcome.exit_code} is outside 0..125 or 101")
        if outcome.stdout != "" or outcome.stderr != "":
            errors.append(f"{label} normal stdout and stderr must be empty")
    elif expected_mode == "panic-forced-unwrap":
        if outcome.exit_code != 101:
            errors.append(f"{label} panic exit code is {outcome.exit_code}, expected 101")
        if outcome.stdout != "":
            errors.append(f"{label} panic stdout is not empty")
        if PANIC_STDERR_PATTERN.fullmatch(outcome.stderr) is None:
            errors.append(f"{label} panic stderr is not the exact single line")
    else:
        errors.append(f"{label} has unknown expected mode {expected_mode}")
    return errors


def write_package(
    work_root: Path, source: str, safe: pathsafe.SafeOutput
) -> Path:
    package_root = work_root / "package"
    source_dir = package_root / "src"
    safe.ensure_dir(source_dir)
    safe.write_text(source_dir / "main.zom", source)
    safe.write_text(
        package_root / "Zom.toml",
        '[package]\nname = "fuzz"\nversion = "0.1.0"\nedition = "2026"\n\n'
        '[[bin]]\nname = "fuzz"\npath = "src/main.zom"\n',
    )
    return package_root


def compile_mir_unit(
    tools: dict[str, Any],
    package_root: Path,
    dump_path: Path,
    log_path: Path,
    deadline: float,
    compile_timeout: float,
    source_text: str,
) -> tuple[Optional[str], Optional[built_mir.Module], Optional[str], Optional[str]]:
    """Return (error_status, module, error_message, dump_text)."""

    timeout = _remaining_timeout(deadline, compile_timeout)
    if timeout is None:
        return "failed", None, "global wall budget exhausted", None
    safe = tools["safe_output"]
    safe.require_file(package_root / "Zom.toml")
    safe.ensure_file(log_path)
    safe.ensure_file(dump_path)
    command = [
        str(tools["zomc"]),
        "compile",
        "--manifest-path",
        str(package_root / "Zom.toml"),
        "--package",
        "fuzz",
        "--bin",
        "fuzz",
        "--emit=mir",
    ]
    proc = run_process(command, package_root, timeout)
    if isinstance(proc, str):
        safe.write_text(log_path, proc + "\n", errors="replace")
        return "failed", None, f"MIR compile failed: {proc}", None
    combined = (proc.stdout + proc.stderr).decode("utf-8", errors="replace")
    safe.write_text(log_path, combined, errors="replace")
    if proc.returncode != 0:
        return "failed", None, f"zomc --emit=mir exited {proc.returncode}", None
    try:
        dump_text = proc.stdout.decode("ascii")
    except UnicodeDecodeError:
        return "error", None, "zomc --emit=mir output is not ASCII", None
    if not dump_text.strip():
        return "error", None, "zomc --emit=mir produced an empty dump", None
    safe.write_text(dump_path, dump_text)
    try:
        module = built_mir.decode_dump(dump_text)
    except built_mir.DecodeError as error:
        return "error", None, f"Built MIR decode failed: {error}", None
    return None, module, None, dump_text


def official_decode_check(
    tools: dict[str, Any],
    dump_path: Path,
    source_path: Path,
    log_path: Path,
    deadline: float,
) -> tuple[bool, str]:
    timeout = _remaining_timeout(deadline, 60.0)
    if timeout is None:
        return False, "global wall budget exhausted"
    safe = tools["safe_output"]
    dump_path = safe.require_file(dump_path)
    source_path = safe.require_file(source_path)
    safe.ensure_file(log_path)
    proc = run_process(
        [
            sys.executable,
            str(tools["official_decoder"]),
            str(dump_path),
            str(source_path),
        ],
        dump_path.parent,
        timeout,
        extra_env={"PYTHONDONTWRITEBYTECODE": "1"},
    )
    if isinstance(proc, str):
        safe.write_text(log_path, proc + "\n", errors="replace")
        return False, f"official decoder invocation failed: {proc}"
    safe.write_text(
        log_path,
        (proc.stdout + proc.stderr).decode("utf-8", errors="replace"),
        errors="replace",
    )
    if proc.returncode != 0 or b"built-mir functions=" not in proc.stdout:
        return False, f"official decode-built-mir.py rejected MIR (exit {proc.returncode})"
    return True, "ok"


def compile_native_opt(
    tools: dict[str, Any],
    package_root: Path,
    output_root: Path,
    opt: str,
    logs_dir: Path,
    unit_id: str,
    deadline: float,
    compile_timeout: float,
) -> tuple[Optional[Path], Optional[str]]:
    timeout = _remaining_timeout(deadline, compile_timeout)
    if timeout is None:
        return None, "global wall budget exhausted"
    safe = tools["safe_output"]
    object_path = output_root / f"module{opt}.o"
    compile_log = logs_dir / f"{unit_id}-compile{opt}.log"
    safe.ensure_file(object_path)
    safe.ensure_file(compile_log)
    command = [
        str(tools["zomc"]),
        "compile",
        "--manifest-path",
        str(package_root / "Zom.toml"),
        "--package",
        "fuzz",
        "--bin",
        "fuzz",
        "--emit=binary",
        opt,
        "-o",
        str(object_path),
    ]
    proc = run_process(command, package_root, timeout)
    if isinstance(proc, str):
        safe.write_text(compile_log, proc + "\n", errors="replace")
        return None, f"binary {opt} compile failed: {proc}"
    safe.write_text(
        compile_log,
        (proc.stdout + proc.stderr).decode("utf-8", errors="replace"),
        errors="replace",
    )
    if proc.returncode != 0:
        return None, f"zomc --emit=binary {opt} failed"
    try:
        object_path = safe.require_file(object_path)
    except pathsafe.OutputPathError:
        return None, f"zomc --emit=binary {opt} failed"
    if object_path.stat().st_size == 0:
        return None, f"zomc --emit=binary {opt} failed"
    executable = output_root / f"fuzz{opt}"
    link_log = logs_dir / f"{unit_id}-link{opt}.log"
    safe.ensure_file(executable)
    safe.ensure_file(link_log)
    link_timeout = _remaining_timeout(deadline, compile_timeout)
    if link_timeout is None:
        return None, "global wall budget exhausted"
    link_command = [
        str(tools["cc"]),
        str(tools["entry_obj"]),
        str(object_path),
        str(tools["runtime_archive"]),
        "-o",
        str(executable),
    ]
    link_proc = run_process(link_command, package_root, link_timeout)
    if isinstance(link_proc, str):
        safe.write_text(link_log, link_proc + "\n", errors="replace")
        return None, f"native link {opt} failed: {link_proc}"
    safe.write_text(
        link_log,
        (link_proc.stdout + link_proc.stderr).decode("utf-8", errors="replace"),
        errors="replace",
    )
    if link_proc.returncode != 0:
        return None, f"native link {opt} failed"
    try:
        executable = safe.require_file(executable)
    except pathsafe.OutputPathError:
        return None, f"native link {opt} failed"
    return executable, None


def _validate_three_way_candidate(
    tools: dict[str, Any],
    package_root: Path,
    work_root: Path,
    baseline: Outcome,
    expected_mode: str,
    bounds_spec: dict[str, Any],
    deadline: float,
    unit_id: str,
) -> dict[str, Any]:
    safe = tools["safe_output"]
    errors: list[str] = []
    native_outcomes: dict[str, Outcome] = {}
    logs_dir = work_root / "logs"
    try:
        safe.ensure_dir(logs_dir)
    except pathsafe.OutputPathError as error:
        errors.append(f"three-way logs directory failed: {error}")
    compile_timeout = float(bounds_spec["compile_timeout_seconds"])
    run_timeout = float(bounds_spec["run_timeout_seconds"])
    max_output_bytes = bounds_spec["max_output_bytes"]
    if not errors:
        for opt in ("-O0", "-O2"):
            try:
                executable, compile_error = compile_native_opt(
                    tools,
                    package_root,
                    work_root,
                    opt,
                    logs_dir,
                    unit_id,
                    deadline,
                    compile_timeout,
                )
            except Exception as error:
                errors.append(f"three-way native {opt} compile error: {error}")
                continue
            if compile_error is not None or executable is None:
                errors.append(
                    f"three-way native {opt} compile failed: {compile_error or 'unknown error'}"
                )
                continue
            remaining = _remaining_timeout(deadline, run_timeout)
            if remaining is None:
                errors.append(f"three-way native {opt}: global wall budget exhausted")
                continue
            try:
                outcome, run_error = run_native_bounded(
                    executable, remaining, max_output_bytes
                )
            except Exception as error:
                errors.append(f"three-way native {opt} run error: {error}")
                continue
            if run_error is not None or outcome is None:
                errors.append(
                    f"three-way native {opt} run failed: {run_error or 'unknown error'}"
                )
                continue
            mode_errors = validate_outcome_mode(outcome, expected_mode, f"native {opt}")
            if mode_errors:
                errors.extend(mode_errors)
                continue
            native_outcomes[opt] = outcome
    if len(native_outcomes) == 2 and not errors:
        comparisons = (
            ("interpreter vs native -O0", baseline, native_outcomes["-O0"]),
            ("interpreter vs native -O2", baseline, native_outcomes["-O2"]),
            ("native -O0 vs native -O2", native_outcomes["-O0"], native_outcomes["-O2"]),
        )
        for label, left, right in comparisons:
            if left.comparable() != right.comparable():
                errors.append(f"three-way mismatch: {label}")
    elif len(native_outcomes) != 2 and not errors:
        errors.append("three-way native outcomes incomplete")
    return {
        "consistent": not errors and len(native_outcomes) == 2,
        "errors": errors,
        "interpreter": baseline.to_dict(),
        "native_o0": native_outcomes["-O0"].to_dict() if "-O0" in native_outcomes else None,
        "native_o2": native_outcomes["-O2"].to_dict() if "-O2" in native_outcomes else None,
    }


def outcome_from_expected(expected: dict[str, Any]) -> Outcome:
    return Outcome(
        exited=True,
        exit_code=expected["exit_code"],
        signal=None,
        stdout=expected["stdout"],
        stderr=expected["stderr"],
    )


def execute_unit(
    unit: dict[str, Any],
    tools: dict[str, Any],
    repo_root: Path,
    deadline: float,
    config: dict[str, Any],
) -> dict[str, Any]:
    unit_id = unit["id"]
    started = time.time()
    bounds_spec = unit["bounds"]
    contract = unit["contract"]
    source_text = unit["source"]
    expected_mode = unit["expected_mode"]
    expected_outcome_data = unit.get("expected_outcome")
    record: dict[str, Any] = {
        "id": unit_id,
        "kind": unit["kind"],
        "seed": unit.get("seed"),
        "profile": unit.get("profile"),
        "source": unit["source_name"],
        "status": "failed",
        "duration_seconds": 0.0,
        "bounds": bounds_spec,
        "mir": None,
        "three_way": None,
        "coverage": None,
        "errors": [],
        "paths": {},
    }
    if time.monotonic() >= deadline:
        record["status"] = "failed"
        record["errors"].append("global wall budget exhausted")
        record["duration_seconds"] = round(time.time() - started, 3)
        log(f"formal-differential-fuzzing: {unit_id}: global wall budget exhausted", error=True)
        return record
    output_dir = tools["output_dir"]
    safe = tools["safe_output"]
    logs_dir = output_dir / "logs"
    safe.ensure_dir(logs_dir)
    work_root = output_dir / "work" / unit_id
    package_root = write_package(work_root, source_text, safe)
    source_path = package_root / "src" / "main.zom"
    source_bytes = source_text.encode("ascii")
    compile_timeout = float(bounds_spec["compile_timeout_seconds"])
    run_timeout = float(bounds_spec["run_timeout_seconds"])
    bounds = machine.Bounds(
        max_steps=bounds_spec["max_steps"],
        max_stack_depth=bounds_spec["max_stack_depth"],
        max_allocations=bounds_spec["max_allocations"],
        max_output_bytes=bounds_spec["max_output_bytes"],
    )
    dump_path = work_root / "module.mir"
    mir_log = logs_dir / f"{unit_id}-compile-mir.log"
    error_status, module, error_message, dump_text = compile_mir_unit(
        tools,
        package_root,
        dump_path,
        mir_log,
        deadline,
        compile_timeout,
        source_text,
    )
    record["paths"]["mir_dump"] = str(dump_path)
    record["paths"]["source"] = str(source_path)
    record["paths"]["package"] = str(package_root)
    if error_status is not None or module is None:
        record["status"] = error_status or "failed"
        record["errors"].append(error_message or "MIR compile failed")
        record["duration_seconds"] = round(time.time() - started, 3)
        log(
            f"formal-differential-fuzzing: {unit_id}: {record['errors'][0]}",
            error=True,
        )
        return record
    record["mir"] = {
        "sha256": module.revision,
        "revision": module.revision,
        "functions": len(module.functions),
        "types": len(module.types),
        "modules": module.module_count,
        "instances": len(module.instances),
        "dump_sha256": minimize.sha256_bytes(dump_text.encode("ascii"))
        if hasattr(minimize, "sha256_bytes")
        else __import__("hashlib").sha256(dump_text.encode("ascii")).hexdigest(),
    }
    try:
        reference = machine.Machine(module, source_bytes, bounds)
    except UnsupportedModel as error:
        record["status"] = "unknown"
        record["errors"].append(str(error))
        record["duration_seconds"] = round(time.time() - started, 3)
        log(f"formal-differential-fuzzing: {unit_id}: unknown ({error})", error=True)
        return record
    except BoundExhausted as error:
        record["status"] = "unknown"
        record["errors"].append(f"bound exhausted: {error}")
        record["duration_seconds"] = round(time.time() - started, 3)
        log(
            f"formal-differential-fuzzing: {unit_id}: unknown (bound exhausted: {error})",
            error=True,
        )
        return record
    except TrapUB as error:
        record["status"] = "failed"
        record["errors"].append(str(error))
        record["duration_seconds"] = round(time.time() - started, 3)
        log(f"formal-differential-fuzzing: {unit_id}: {error}", error=True)
        return record
    except built_mir.DecodeError as error:
        record["status"] = "error"
        record["errors"].append(f"MIR semantic resolution failed: {error}")
        record["duration_seconds"] = round(time.time() - started, 3)
        log(f"formal-differential-fuzzing: {unit_id}: {record['errors'][0]}", error=True)
        return record
    except Exception as error:  # pragma: no cover - fail closed
        record["status"] = "error"
        record["errors"].append(f"interpreter initialization failure: {error}")
        record["duration_seconds"] = round(time.time() - started, 3)
        log(f"formal-differential-fuzzing: {unit_id}: {record['errors'][0]}", error=True)
        return record
    decoder_log = logs_dir / f"{unit_id}-official-decoder.log"
    decoder_ok, decoder_message = official_decode_check(
        tools, dump_path, source_path, decoder_log, deadline
    )
    record["official_decoder"] = {"ok": decoder_ok, "message": decoder_message}
    if not decoder_ok:
        record["status"] = "error"
        record["errors"].append(decoder_message)
        record["duration_seconds"] = round(time.time() - started, 3)
        log(f"formal-differential-fuzzing: {unit_id}: {decoder_message}", error=True)
        return record
    if time.monotonic() >= deadline:
        record["status"] = "failed"
        record["errors"].append("global wall budget exhausted")
        record["duration_seconds"] = round(time.time() - started, 3)
        log(f"formal-differential-fuzzing: {unit_id}: global wall budget exhausted", error=True)
        return record
    try:
        interpreter_outcome, events = reference.run()
    except UnsupportedModel as error:
        record["status"] = "unknown"
        record["errors"].append(str(error))
        record["duration_seconds"] = round(time.time() - started, 3)
        log(f"formal-differential-fuzzing: {unit_id}: unknown ({error})", error=True)
        return record
    except BoundExhausted as error:
        record["status"] = "unknown"
        record["errors"].append(f"bound exhausted: {error}")
        record["duration_seconds"] = round(time.time() - started, 3)
        log(
            f"formal-differential-fuzzing: {unit_id}: unknown (bound exhausted: {error})",
            error=True,
        )
        return record
    except TrapUB as error:
        record["status"] = "failed"
        record["errors"].append(str(error))
        record["duration_seconds"] = round(time.time() - started, 3)
        log(f"formal-differential-fuzzing: {unit_id}: {error}", error=True)
        return record
    except built_mir.DecodeError as error:
        record["status"] = "error"
        record["errors"].append(f"MIR semantic resolution failed: {error}")
        record["duration_seconds"] = round(time.time() - started, 3)
        log(f"formal-differential-fuzzing: {unit_id}: {record['errors'][0]}", error=True)
        return record
    except Exception as error:  # pragma: no cover - fail closed
        record["status"] = "error"
        record["errors"].append(f"interpreter failure: {error}")
        record["duration_seconds"] = round(time.time() - started, 3)
        log(f"formal-differential-fuzzing: {unit_id}: {record['errors'][0]}", error=True)
        return record
    coverage_result = coverage.check_coverage(events, contract)
    record["coverage"] = {
        "ok": coverage_result.ok,
        "failures": coverage_result.failures,
        "observed": coverage_result.observed,
        "contract": coverage_result.contract,
    }
    record["interpreter_outcome"] = interpreter_outcome.to_dict()
    errors: list[str] = []
    if not coverage_result.ok:
        errors.extend(f"coverage: {failure}" for failure in coverage_result.failures)
    errors.extend(validate_outcome_mode(interpreter_outcome, expected_mode, "interpreter"))
    native_outcomes: dict[str, Optional[Outcome]] = {"-O0": None, "-O2": None}
    native_errors: dict[str, str] = {}
    for opt in ("-O0", "-O2"):
        if time.monotonic() >= deadline:
            native_errors[opt] = "global wall budget exhausted"
            continue
        executable, native_error = compile_native_opt(
            tools,
            package_root,
            work_root,
            opt,
            logs_dir,
            unit_id,
            deadline,
            compile_timeout,
        )
        if native_error is not None or executable is None:
            native_errors[opt] = native_error or "native compile failed"
            continue
        run_timeout_remaining = _remaining_timeout(deadline, run_timeout)
        if run_timeout_remaining is None:
            native_errors[opt] = "global wall budget exhausted"
            continue
        try:
            outcome, run_error = run_native_bounded(
                executable, run_timeout_remaining, bounds_spec["max_output_bytes"]
            )
        except BoundExhausted as error:
            record["status"] = "unknown"
            record["errors"].append(f"native {opt} output bound exceeded: {error}")
            record["duration_seconds"] = round(time.time() - started, 3)
            log(
                f"formal-differential-fuzzing: {unit_id}: unknown ({record['errors'][-1]})",
                error=True,
            )
            return record
        if run_error is not None or outcome is None:
            native_errors[opt] = f"native {opt} {run_error or 'run failed'}"
            continue
        native_outcomes[opt] = outcome
        errors.extend(validate_outcome_mode(outcome, expected_mode, f"native {opt}"))
    if native_errors:
        for opt, message in sorted(native_errors.items()):
            errors.append(f"native {opt}: {message}")
    three_way = {
        "interpreter": interpreter_outcome.to_dict(),
        "native_o0": native_outcomes["-O0"].to_dict() if native_outcomes["-O0"] else None,
        "native_o2": native_outcomes["-O2"].to_dict() if native_outcomes["-O2"] else None,
    }
    record["three_way"] = three_way
    if native_outcomes["-O0"] is not None and native_outcomes["-O2"] is not None:
        comparisons = (
            ("interpreter vs native -O0", interpreter_outcome, native_outcomes["-O0"]),
            ("interpreter vs native -O2", interpreter_outcome, native_outcomes["-O2"]),
            ("native -O0 vs native -O2", native_outcomes["-O0"], native_outcomes["-O2"]),
        )
        for label, left, right in comparisons:
            if left.comparable() != right.comparable():
                errors.append(f"three-way mismatch: {label}")
    else:
        errors.append("three-way oracle inputs are incomplete")
    if expected_outcome_data is not None:
        expected_outcome = outcome_from_expected(expected_outcome_data)
        for label, outcome in (
            ("interpreter", interpreter_outcome),
            ("native -O0", native_outcomes["-O0"]),
            ("native -O2", native_outcomes["-O2"]),
        ):
            if outcome is None or outcome.comparable() != expected_outcome.comparable():
                errors.append(f"{label} outcome does not match expected regression metadata")
    if time.monotonic() >= deadline:
        errors.append("global wall budget exhausted")
    record["errors"] = errors
    if any(error.startswith("global wall budget exhausted") for error in errors):
        record["status"] = "failed"
    elif errors:
        record["status"] = "failed"
    else:
        record["status"] = "passed"
    record["duration_seconds"] = round(time.time() - started, 3)
    if record["status"] == "passed":
        steps = record["coverage"]["observed"]["steps"] if record["coverage"] else 0
        log(
            f"formal-differential-fuzzing: {unit_id} passed "
            f"(exit={interpreter_outcome.exit_code}, steps={steps}, coverage=ok, "
            f"duration={record['duration_seconds']}s)"
        )
    else:
        log(
            f"formal-differential-fuzzing: {unit_id} {record['status']}: "
            + "; ".join(errors),
            error=True,
        )
    return record


def _load_unit_module(
    unit_record: dict[str, Any], safe: pathsafe.SafeOutput
) -> tuple[built_mir.Module, bytes, Outcome]:
    dump_path = safe.require_file(unit_record["paths"]["mir_dump"])
    source_path = safe.require_file(unit_record["paths"]["source"])
    module = built_mir.decode_dump(safe.read_text(dump_path))
    source_bytes = safe.read_bytes(source_path)
    machine.resolve_function_names(module, source_bytes)
    outcome_data = unit_record["interpreter_outcome"]
    baseline = Outcome(
        exited=outcome_data["exited"],
        exit_code=outcome_data["exit_code"],
        signal=outcome_data["signal"],
        stdout=outcome_data["stdout"],
        stderr=outcome_data["stderr"],
    )
    return module, source_bytes, baseline


def apply_mutation_record(
    unit_record: dict[str, Any],
    spec: dict[str, Any],
    tools: dict[str, Any],
    deadline: float,
) -> dict[str, Any]:
    started = time.time()
    record: dict[str, Any] = {
        "id": spec["id"],
        "target": spec.get("target"),
        "kind": spec.get("kind"),
        "fault_class": spec.get("fault_class"),
        "summary": spec.get("summary"),
        "status": "error",
        "reason": "",
        "duration_seconds": 0.0,
        "validation": {},
        "diff": None,
        "signature": None,
    }
    if time.monotonic() >= deadline:
        record["reason"] = "global wall budget exhausted"
        record["duration_seconds"] = round(time.time() - started, 3)
        return record
    if unit_record.get("status") != "passed":
        record["reason"] = "mutation target unit did not pass baseline oracle"
        record["duration_seconds"] = round(time.time() - started, 3)
        return record
    try:
        module, source_bytes, baseline = _load_unit_module(
            unit_record, tools["safe_output"]
        )
    except Exception as error:
        record["reason"] = f"cannot load target module: {error}"
        record["duration_seconds"] = round(time.time() - started, 3)
        return record
    bounds = machine.Bounds(
        max_steps=unit_record["bounds"]["max_steps"],
        max_stack_depth=unit_record["bounds"]["max_stack_depth"],
        max_allocations=unit_record["bounds"]["max_allocations"],
        max_output_bytes=unit_record["bounds"]["max_output_bytes"],
    )
    if spec["kind"] == "interpreter":
        try:
            mutated_module, changed = minimize.apply_isolated_meta_mutation(
                module, spec["hook"]
            )
        except minimize.MutationError as error:
            record["reason"] = str(error)
            record["duration_seconds"] = round(time.time() - started, 3)
            return record
        record["validation"] = {
            "independent_codec": "ok",
            "official_decoder": "not-applicable",
            "changed_operations": changed,
        }
        if changed == 0:
            record["status"] = "survived"
            record["reason"] = "no-op isolated meta mutation leaves MIR semantics unchanged"
            record["duration_seconds"] = round(time.time() - started, 3)
            return record
        try:
            mutant_outcome, _ = minimize.run_machine(mutated_module, source_bytes, bounds)
        except (UnsupportedModel, BoundExhausted, TrapUB, built_mir.DecodeError, ModelError) as error:
            record["status"] = "error"
            record["reason"] = f"mutated MIR execution failed: {error}"
            record["duration_seconds"] = round(time.time() - started, 3)
            return record
        record["signature"] = minimize.outcome_signature(baseline, mutant_outcome)
        record["diff"] = {
            "baseline": baseline.to_dict(),
            "mutant": mutant_outcome.to_dict(),
        }
        if baseline.comparable() != mutant_outcome.comparable():
            record["status"] = "killed"
            record["reason"] = "isolated meta mutation outcome differs from baseline"
        else:
            record["status"] = "survived"
            record["reason"] = "isolated meta mutation outcome equals baseline"
        record["duration_seconds"] = round(time.time() - started, 3)
        return record
    if spec["kind"] == "mir":
        selector = spec.get("selector", {})
        replacement = spec.get("replacement", {})
        try:
            mutated_module, patched_dump, changed, description = minimize.apply_mir_mutation(
                module, selector, replacement
            )
        except minimize.MutationError as error:
            record["status"] = "error"
            record["reason"] = str(error)
            record["validation"] = {
                "independent_codec": "error",
                "official_decoder": "not-run",
            }
            record["duration_seconds"] = round(time.time() - started, 3)
            return record
        if not changed or mutated_module is None or patched_dump is None:
            record["status"] = "survived"
            record["reason"] = "no-op mutation leaves MIR bytes unchanged"
            record["validation"] = {
                "independent_codec": "ok",
                "official_decoder": "not-applicable",
                "description": description,
            }
            record["duration_seconds"] = round(time.time() - started, 3)
            return record
        safe = tools["safe_output"]
        mutation_dir = (
            Path(tools["output_dir"]) / "work" / unit_record["id"] / "mutations" / spec["id"]
        )
        safe.ensure_dir(mutation_dir)
        mutated_path = mutation_dir / "mutated.mir"
        safe.write_text(mutated_path, patched_dump)
        decoder_log = mutation_dir / "official-decoder.log"
        safe.ensure_file(decoder_log)
        source_path = safe.require_file(unit_record["paths"]["source"])
        timeout = _remaining_timeout(deadline, 60.0)
        if timeout is None:
            record["reason"] = "global wall budget exhausted"
            record["duration_seconds"] = round(time.time() - started, 3)
            return record
        official_proc = run_process(
            [
                sys.executable,
                str(tools["official_decoder"]),
                str(mutated_path),
                str(source_path),
            ],
            mutation_dir,
            timeout,
            extra_env={"PYTHONDONTWRITEBYTECODE": "1"},
        )
        if isinstance(official_proc, str):
            safe.write_text(decoder_log, official_proc + "\n", errors="replace")
            record["status"] = "error"
            record["reason"] = f"official decoder invocation failed: {official_proc}"
            record["validation"] = {
                "independent_codec": "ok",
                "official_decoder": "error",
                "description": description,
            }
            record["duration_seconds"] = round(time.time() - started, 3)
            return record
        safe.write_text(
            decoder_log,
            (official_proc.stdout + official_proc.stderr).decode("utf-8", errors="replace"),
            errors="replace",
        )
        if (
            official_proc.returncode != 0
            or b"built-mir functions=" not in official_proc.stdout
        ):
            record["status"] = "error"
            record["reason"] = (
                f"official decode-built-mir.py rejected mutated MIR "
                f"(exit {official_proc.returncode})"
            )
            record["validation"] = {
                "independent_codec": "ok",
                "official_decoder": "error",
                "official_exit_code": official_proc.returncode,
                "description": description,
            }
            record["duration_seconds"] = round(time.time() - started, 3)
            return record
        record["validation"] = {
            "independent_codec": "ok",
            "official_decoder": "ok",
            "official_exit_code": official_proc.returncode,
            "description": description,
            "mutated_sha256": minimize.sha256_bytes(patched_dump.encode("ascii"))
            if hasattr(minimize, "sha256_bytes")
            else __import__("hashlib").sha256(patched_dump.encode("ascii")).hexdigest(),
        }
        try:
            mutant_outcome, _ = minimize.run_machine(mutated_module, source_bytes, bounds)
        except UnsupportedModel as error:
            record["status"] = "error"
            record["reason"] = f"mutated MIR is unsupported: {error}"
            record["duration_seconds"] = round(time.time() - started, 3)
            return record
        except BoundExhausted as error:
            record["status"] = "error"
            record["reason"] = f"mutated MIR exhausted bound: {error}"
            record["duration_seconds"] = round(time.time() - started, 3)
            return record
        except TrapUB as error:
            record["status"] = "error"
            record["reason"] = f"mutated MIR trapped: {error}"
            record["duration_seconds"] = round(time.time() - started, 3)
            return record
        except built_mir.DecodeError as error:
            record["status"] = "error"
            record["reason"] = f"mutated MIR decode failed: {error}"
            record["duration_seconds"] = round(time.time() - started, 3)
            return record
        record["signature"] = minimize.outcome_signature(baseline, mutant_outcome)
        record["diff"] = {
            "baseline": baseline.to_dict(),
            "mutant": mutant_outcome.to_dict(),
        }
        if baseline.comparable() != mutant_outcome.comparable():
            record["status"] = "killed"
            record["reason"] = "mutated MIR outcome differs from baseline"
        else:
            record["status"] = "survived"
            record["reason"] = "mutated MIR outcome equals baseline"
        record["duration_seconds"] = round(time.time() - started, 3)
        return record
    record["reason"] = f"unsupported mutation kind: {spec.get('kind')}"
    record["duration_seconds"] = round(time.time() - started, 3)
    return record


def _build_minimizer_evaluator(
    seed: int,
    profile: str,
    limited: bool,
    mutation_spec: dict[str, Any],
    contract: dict[str, Any],
    expected_mode: str,
    bounds_spec: dict[str, Any],
    tools: dict[str, Any],
    deadline: float,
    original_signature: dict[str, Any],
    counter: dict[str, int],
) -> Any:
    bounds = machine.Bounds(
        max_steps=bounds_spec["max_steps"],
        max_stack_depth=bounds_spec["max_stack_depth"],
        max_allocations=bounds_spec["max_allocations"],
        max_output_bytes=bounds_spec["max_output_bytes"],
    )
    compile_timeout = float(bounds_spec["compile_timeout_seconds"])

    def evaluator(source: str) -> dict[str, Any]:
        if time.monotonic() >= deadline:
            return {"ok": False, "reason": "global wall budget exhausted"}
        counter["candidates"] = counter.get("candidates", 0) + 1
        candidate_index = counter["candidates"]
        work_root = (
            Path(tools["output_dir"])
            / "work"
            / "minimize"
            / f"seed-{seed}"
            / f"candidate-{candidate_index}"
        )
        try:
            safe = tools["safe_output"]
            package_root = write_package(work_root, source, safe)
            source_path = package_root / "src" / "main.zom"
            dump_path = work_root / "module.mir"
            log_path = work_root / "compile-mir.log"
            status, module, error_message, dump_text = compile_mir_unit(
                tools,
                package_root,
                dump_path,
                log_path,
                deadline,
                compile_timeout,
                source,
            )
            if status is not None or module is None:
                return {"ok": False, "reason": error_message or "compile failed"}
            if time.monotonic() >= deadline:
                return {"ok": False, "reason": "global wall budget exhausted"}
            source_bytes = source.encode("ascii")
            baseline, events = minimize.run_machine(module, source_bytes, bounds)
            coverage_result = coverage.check_coverage(events, contract)
            if not coverage_result.ok:
                return {"ok": False, "reason": "coverage contract failed"}
            mode_errors = validate_outcome_mode(baseline, expected_mode, "candidate")
            if mode_errors:
                return {"ok": False, "reason": "; ".join(mode_errors)}
            if mutation_spec["kind"] == "interpreter":
                mutated_module, changed = minimize.apply_isolated_meta_mutation(
                    module, mutation_spec["hook"]
                )
                if changed == 0:
                    return {"ok": False, "reason": "meta mutation is no-op"}
            else:
                mutated_module, patched_dump, changed, _ = minimize.apply_mir_mutation(
                    module,
                    mutation_spec.get("selector", {}),
                    mutation_spec.get("replacement", {}),
                )
                if not changed or mutated_module is None or patched_dump is None:
                    return {"ok": False, "reason": "MIR mutation is no-op"}
                mutation_dir = work_root / "mutation"
                safe.ensure_dir(mutation_dir)
                mutated_path = mutation_dir / "mutated.mir"
                safe.write_text(mutated_path, patched_dump)
                decoder_log = mutation_dir / "official-decoder.log"
                safe.ensure_file(decoder_log)
                official_ok, official_message = official_decode_check(
                    tools, mutated_path, source_path, decoder_log, deadline
                )
                if not official_ok:
                    return {"ok": False, "reason": official_message}
            mutant, _ = minimize.run_machine(mutated_module, source_bytes, bounds)
            signature = minimize.outcome_signature(baseline, mutant)
            if baseline.comparable() == mutant.comparable():
                return {"ok": False, "reason": "mutation survived"}
            if signature != original_signature:
                return {"ok": False, "reason": "signature changed"}
            three_way = _validate_three_way_candidate(
                tools,
                package_root,
                work_root,
                baseline,
                expected_mode,
                bounds_spec,
                deadline,
                f"minimize-seed-{seed}-candidate-{candidate_index}",
            )
            if not three_way.get("consistent"):
                return {
                    "ok": False,
                    "reason": "three-way validation failed: "
                    + "; ".join(three_way.get("errors", []) or ["unknown error"]),
                    "three_way": three_way,
                }
            return {
                "ok": True,
                "signature": signature,
                "baseline": baseline.to_dict(),
                "mutant": mutant.to_dict(),
                "three_way": three_way,
                "divergence_category": minimize.divergence_category(signature),
                "lines": len(source.splitlines()),
            }
        except Exception as error:
            return {"ok": False, "reason": str(error)}

    return evaluator


def _run_minimization(
    seed_entry: dict[str, Any],
    mutation_spec: dict[str, Any],
    contract: dict[str, Any],
    tools: dict[str, Any],
    deadline: float,
    output_dir: Path,
) -> dict[str, Any]:
    seed = seed_entry["seed"]
    profile = seed_entry["profile"]
    limited = "tier0" in seed_entry["tiers"]
    started = time.time()
    program = generator.generate_program(seed, profile, limited=limited)
    original_source = generator.render_program(program)
    original_lines = len(original_source.splitlines())
    original_functions = program.function_count()
    bounds_spec = seed_entry["bounds"]
    expected_mode = seed_entry["expected_mode"]
    bounds = machine.Bounds(
        max_steps=bounds_spec["max_steps"],
        max_stack_depth=bounds_spec["max_stack_depth"],
        max_allocations=bounds_spec["max_allocations"],
        max_output_bytes=bounds_spec["max_output_bytes"],
    )

    def failed_result(error: str, **extra: Any) -> dict[str, Any]:
        result: dict[str, Any] = {
            "status": "failed",
            "seed": seed,
            "profile": profile,
            "mutation": mutation_spec["id"],
            "before_lines": original_lines,
            "after_lines": original_lines,
            "before_functions": original_functions,
            "after_functions": original_functions,
            "reduction_lines": 0,
            "reduction_functions": 0,
            "attempts": 0,
            "accepted": [],
            "signature": None,
            "duration_seconds": round(time.time() - started, 3),
            "error": error,
        }
        result.update(extra)
        return result

    safe = tools["safe_output"]
    work_root = output_dir / "work" / "minimize" / f"seed-{seed}" / "original"
    package_root = write_package(work_root, original_source, safe)
    dump_path = work_root / "module.mir"
    log_path = work_root / "compile-mir.log"
    status, module, error_message, dump_text = compile_mir_unit(
        tools,
        package_root,
        dump_path,
        log_path,
        deadline,
        float(bounds_spec["compile_timeout_seconds"]),
        original_source,
    )
    if status is not None or module is None:
        return failed_result(error_message or "original compile failed")
    source_bytes = original_source.encode("ascii")
    try:
        baseline, events = minimize.run_machine(module, source_bytes, bounds)
        coverage_result = coverage.check_coverage(events, contract)
        if not coverage_result.ok:
            return failed_result("original coverage contract failed")
        mode_errors = validate_outcome_mode(baseline, expected_mode, "original")
        if mode_errors:
            raise minimize.MinimizeError("; ".join(mode_errors))
        if mutation_spec["kind"] == "interpreter":
            mutated_module, changed = minimize.apply_isolated_meta_mutation(
                module, mutation_spec["hook"]
            )
            if changed == 0:
                raise minimize.MinimizeError("original meta mutation is a no-op")
        else:
            mutated_module, patched_dump, changed, _ = minimize.apply_mir_mutation(
                module,
                mutation_spec.get("selector", {}),
                mutation_spec.get("replacement", {}),
            )
            if not changed or mutated_module is None or patched_dump is None:
                raise minimize.MinimizeError("original MIR mutation is a no-op")
            mutation_dir = work_root / "mutation"
            safe.ensure_dir(mutation_dir)
            mutated_path = mutation_dir / "mutated.mir"
            safe.write_text(mutated_path, patched_dump)
            official_ok, official_message = official_decode_check(
                tools,
                mutated_path,
                package_root / "src" / "main.zom",
                mutation_dir / "official-decoder.log",
                deadline,
            )
            if not official_ok:
                raise minimize.MinimizeError(official_message)
        mutant, _ = minimize.run_machine(mutated_module, source_bytes, bounds)
        if baseline.comparable() == mutant.comparable():
            raise minimize.MinimizeError("original mutation survived")
        signature = minimize.outcome_signature(baseline, mutant)
        original_three_way = _validate_three_way_candidate(
            tools,
            package_root,
            work_root,
            baseline,
            expected_mode,
            bounds_spec,
            deadline,
            f"minimize-seed-{seed}-original",
        )
        if not original_three_way.get("consistent"):
            raise minimize.MinimizeError(
                "original three-way validation failed: "
                + "; ".join(original_three_way.get("errors", []) or ["unknown error"])
            )
        original_baseline = baseline.to_dict()
        original_mutant = mutant.to_dict()
    except Exception as error:
        return failed_result(str(error))
    divergence = minimize.divergence_category(signature)
    counter: dict[str, int] = {}
    evaluator = _build_minimizer_evaluator(
        seed,
        profile,
        limited,
        mutation_spec,
        contract,
        expected_mode,
        bounds_spec,
        tools,
        deadline,
        signature,
        counter,
    )
    outcome = minimize.minimize_program(program, signature, evaluator)
    final_detail = evaluator(outcome.source)
    if not final_detail.get("ok"):
        return failed_result(
            "final three-way validation failed: "
            + str(final_detail.get("reason", "unknown error"))
        )
    if final_detail.get("signature") != signature:
        return failed_result("final validation signature changed")
    final_three_way = final_detail.get("three_way") or {}
    if not final_three_way.get("consistent") or final_detail.get("signature") != signature:
        return failed_result("final three-way validation failed")
    final_category = final_detail.get("divergence_category") or minimize.divergence_category(
        final_detail.get("signature", signature)
    )
    before_record = {
        "baseline": original_baseline,
        "mutant": original_mutant,
        "signature": signature,
        "divergence_category": divergence,
        "three_way": original_three_way,
    }
    after_record = {
        "baseline": final_detail["baseline"],
        "mutant": final_detail["mutant"],
        "signature": final_detail["signature"],
        "divergence_category": final_category,
        "three_way": final_three_way,
    }
    reduction_lines = outcome.before_lines - outcome.after_lines
    result = {
        "status": "passed" if reduction_lines > 0 else "failed",
        "seed": seed,
        "profile": profile,
        "mutation": mutation_spec["id"],
        "mutation_hook": mutation_spec.get("hook"),
        "before_lines": outcome.before_lines,
        "after_lines": outcome.after_lines,
        "before_functions": outcome.before_functions,
        "after_functions": outcome.after_functions,
        "reduction_lines": reduction_lines,
        "reduction_functions": outcome.before_functions - outcome.after_functions,
        "attempts": outcome.attempts,
        "accepted": outcome.accepted,
        "signature": signature,
        "divergence_category": divergence,
        "before": before_record,
        "after": after_record,
        "three_way_validation": {
            "before_consistent": bool(original_three_way.get("consistent")),
            "after_consistent": bool(final_three_way.get("consistent")),
            "accepted_candidates_validated": len(outcome.accepted),
            "final_validated": True,
        },
        "duration_seconds": round(time.time() - started, 3),
        "minimized_source": outcome.source,
    }
    if reduction_lines <= 0:
        result["status"] = "failed"
        result["error"] = "minimization did not reduce source lines"
        result.pop("minimized_source", None)
    return result

def _select_units(
    tier: str,
    seed_count: Optional[int],
    bundle: dict[str, Any],
    catalog: dict[str, Any],
    regressions: list[dict[str, Any]],
    script_dir: Path,
) -> tuple[list[dict[str, Any]], list[str]]:
    errors: list[str] = []
    entries = sorted(catalog["entries"], key=lambda entry: entry["seed"])
    if tier == "tier0":
        if seed_count is not None and seed_count != bundle["tiers"]["tier0"]["smoke_seeds"]:
            errors.append("tier0 uses exactly four smoke seeds")
        selected_seeds = [entry for entry in entries if "tier0" in entry["tiers"]]
    else:
        count = seed_count if seed_count is not None else bundle["tiers"]["tier1"]["default_seed_count"]
        if count <= 0 or count > len(entries):
            errors.append(f"seed count {count} is outside catalog bounds 1..{len(entries)}")
        selected_seeds = entries[: max(0, min(count, len(entries)))]
    units: list[dict[str, Any]] = []
    for metadata in regressions:
        source_path = script_dir / "regression" / metadata["source"]
        try:
            source_text = source_path.read_bytes().decode("ascii")
        except Exception as error:
            errors.append(f"regression {metadata.get('id')} source unavailable: {error}")
            continue
        conditions: list[str] = []
        contract = load_contract(script_dir, metadata["coverage_contract"], conditions)
        errors.extend(conditions)
        if contract is None:
            continue
        units.append(
            {
                "id": metadata["id"],
                "kind": "regression",
                "seed": metadata.get("minimized_from_seed"),
                "profile": None,
                "source_name": metadata["source"],
                "source": source_text,
                "contract": contract,
                "expected_mode": metadata["expected_mode"],
                "expected_outcome": {
                    "exit_code": metadata["exit_code"],
                    "stdout": metadata["stdout"],
                    "stderr": metadata["stderr"],
                },
                "bounds": {
                    "compile_timeout_seconds": bundle["bounds"]["compile_timeout_seconds"],
                    "run_timeout_seconds": bundle["bounds"]["run_timeout_seconds"],
                    "max_steps": bundle["bounds"]["max_steps"],
                    "max_stack_depth": bundle["bounds"]["max_stack_depth"],
                    "max_allocations": bundle["bounds"]["max_allocations"],
                    "max_output_bytes": bundle["bounds"]["max_output_bytes"],
                },
                "metadata": metadata,
            }
        )
    for entry in selected_seeds:
        conditions: list[str] = []
        contract = load_contract(script_dir, entry["coverage_contract"], conditions)
        errors.extend(conditions)
        if contract is None:
            continue
        limited = "tier0" in entry["tiers"]
        source = generator.generate_source(entry["seed"], entry["profile"], limited=limited)
        units.append(
            {
                "id": f"seed-{entry['seed']}",
                "kind": "seed",
                "seed": entry["seed"],
                "profile": entry["profile"],
                "source_name": f"seed-{entry['seed']}.zom",
                "source": source,
                "contract": contract,
                "expected_mode": entry["expected_mode"],
                "expected_outcome": None,
                "bounds": entry["bounds"],
                "metadata": entry,
            }
        )
    return units, errors


def _tool_identity(tools: dict[str, Any], repo_root: Path, manifest_sha: str) -> dict[str, Any]:
    identity: dict[str, Any] = {
        "python": {"executable": sys.executable, "release": sys.version.split()[0]},
        "zomc": {
            "binary": str(tools["zomc"]),
            "release": tools.get("zomc_version", ""),
            "sha256": sha256_file(tools["zomc"]),
        },
        "cc": {
            "binary": str(tools["cc"]),
            "release": tools.get("cc_version", ""),
            "sha256": sha256_file(tools["cc"]) if Path(tools["cc"]).is_file() else "",
        },
        "official_decoder": {
            "file": "decode-built-mir.py",
            "sha256": sha256_file(tools["official_decoder"]),
        },
    }
    if tools.get("entry_obj") is not None:
        identity["runtime"] = {
            "entry_object": {"file": "entry.o", "sha256": sha256_file(tools["entry_obj"])},
            "runtime_archive": {
                "file": "libruntime.a",
                "sha256": sha256_file(tools["runtime_archive"]),
            },
        }
    return identity


def _repository_identity(repo_root: Path) -> dict[str, Any]:
    try:
        head = subprocess.run(
            ["git", "-c", "safe.directory=*", "-C", str(repo_root), "rev-parse", "HEAD"],
            capture_output=True,
            text=True,
            stdin=subprocess.DEVNULL,
        ).stdout.strip()
    except OSError:
        head = "unknown"
    try:
        status_output = subprocess.run(
            ["git", "-c", "safe.directory=*", "-C", str(repo_root), "status", "--porcelain"],
            capture_output=True,
            text=True,
            stdin=subprocess.DEVNULL,
        ).stdout
    except OSError:
        status_output = ""
    return {"head": head, "dirty": bool(status_output.strip())}


def _write_receipt(
    safe: pathsafe.SafeOutput, receipt: dict[str, Any], filename: str = "assurance-run.json"
) -> Path:
    path = safe.root / filename
    return safe.write_text_atomic(
        path, json.dumps(receipt, indent=2, sort_keys=True, ensure_ascii=True) + "\n"
    )


def run_command(script_dir: Path, repo_root: Path, args: list[str]) -> int:
    tier_name = ""
    seed_count: Optional[int] = None
    wall_budget: Optional[float] = None
    workers = min(4, os.cpu_count() or 1)
    mutation_requested = False
    index = 0
    while index < len(args):
        argument = args[index]
        if argument == "--tier" and index + 1 < len(args):
            tier_name = args[index + 1]
            index += 2
        elif argument.startswith("--tier="):
            tier_name = argument.split("=", 1)[1]
            index += 1
        elif argument == "--seed-count" and index + 1 < len(args):
            seed_count = _parse_positive_int(args[index + 1])
            if seed_count is None:
                log("formal-differential-fuzzing: --seed-count must be a positive integer", error=True)
                return 2
            index += 2
        elif argument.startswith("--seed-count="):
            seed_count = _parse_positive_int(argument.split("=", 1)[1])
            if seed_count is None:
                log("formal-differential-fuzzing: --seed-count must be a positive integer", error=True)
                return 2
            index += 1
        elif argument == "--wall-budget-seconds" and index + 1 < len(args):
            wall_budget = _parse_number(args[index + 1])
            if wall_budget is None:
                log("formal-differential-fuzzing: --wall-budget-seconds must be non-negative", error=True)
                return 2
            index += 2
        elif argument.startswith("--wall-budget-seconds="):
            wall_budget = _parse_number(argument.split("=", 1)[1])
            if wall_budget is None:
                log("formal-differential-fuzzing: --wall-budget-seconds must be non-negative", error=True)
                return 2
            index += 1
        elif argument == "--workers" and index + 1 < len(args):
            parsed = _parse_positive_int(args[index + 1])
            if parsed is None:
                log("formal-differential-fuzzing: --workers must be a positive integer", error=True)
                return 2
            workers = parsed
            index += 2
        elif argument.startswith("--workers="):
            parsed = _parse_positive_int(argument.split("=", 1)[1])
            if parsed is None:
                log("formal-differential-fuzzing: --workers must be a positive integer", error=True)
                return 2
            workers = parsed
            index += 1
        elif argument == "--mutation":
            mutation_requested = True
            index += 1
        else:
            log(f"formal-differential-fuzzing: unknown option: {argument}", error=True)
            usage()
            return 2
    if tier_name not in ("tier0", "tier1"):
        log("formal-differential-fuzzing: --tier must be tier0 or tier1", error=True)
        return 2
    if verify_manifest(script_dir, repo_root) != 0:
        return 2
    tools, tool_rc = check_tools_for_run(repo_root)
    if tool_rc != 0 or tools is None:
        return 2
    output_dir = tools["output_dir"]
    safe_output = tools["safe_output"]
    bundle = load_bundle(repo_root)
    try:
        safe_output.ensure_dir(output_dir / "logs")
    except pathsafe.OutputPathError as error:
        log(f"formal-differential-fuzzing: {error}", error=True)
        return 2
    catalog = load_catalog(script_dir)
    regressions = load_regressions(script_dir)
    mutation_specs = load_mutations(script_dir)
    units, unit_errors = _select_units(
        tier_name, seed_count, bundle, catalog, regressions, script_dir
    )
    if unit_errors:
        for error in unit_errors:
            log(f"formal-differential-fuzzing: {error}", error=True)
        return 2
    if not units:
        log("formal-differential-fuzzing: no units selected", error=True)
        return 2
    budget = wall_budget
    if budget is None:
        budget_key = (
            "wall_budget_tier0_seconds" if tier_name == "tier0" else "wall_budget_tier1_seconds"
        )
        budget = float(bundle["bounds"][budget_key])
    deadline = time.monotonic() + budget
    started_utc = time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())
    run_started = time.time()
    unit_results: dict[str, dict[str, Any]] = {}
    if workers > 1 and len(units) > 1:
        with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as executor:
            futures = {
                executor.submit(execute_unit, unit, tools, repo_root, deadline, bundle): unit["id"]
                for unit in units
            }
            for future in concurrent.futures.as_completed(futures):
                unit_id = futures[future]
                try:
                    record = future.result()
                except Exception as error:  # pragma: no cover - fail closed
                    record = {
                        "id": unit_id,
                        "kind": "unknown",
                        "status": "error",
                        "duration_seconds": 0.0,
                        "errors": [f"worker failure: {error}"],
                        "paths": {},
                    }
                    log(f"formal-differential-fuzzing: {unit_id}: worker failure: {error}", error=True)
                unit_results[unit_id] = record
    else:
        for unit in units:
            unit_results[unit["id"]] = execute_unit(unit, tools, repo_root, deadline, bundle)
    ordered_unit_records = [unit_results[unit["id"]] for unit in units if unit["id"] in unit_results]
    overall_failed = any(record["status"] != "passed" for record in ordered_unit_records)
    if time.monotonic() >= deadline:
        overall_failed = True
    mutation_records: list[dict[str, Any]] = []
    minimization_record: Optional[dict[str, Any]] = None
    if mutation_requested:
        if time.monotonic() >= deadline:
            overall_failed = True
            log("formal-differential-fuzzing: global wall budget exhausted before mutations", error=True)
        else:
            for mid in sorted(mutation_specs.keys()):
                spec = mutation_specs[mid]
                target = spec.get("target", {})
                if target.get("kind") == "seed":
                    target_id = f"seed-{target.get('seed')}"
                else:
                    target_id = str(target.get("id"))
                target_record = unit_results.get(target_id)
                if target_record is None:
                    record = {
                        "id": mid,
                        "target": target,
                        "kind": spec.get("kind"),
                        "fault_class": spec.get("fault_class"),
                        "summary": spec.get("summary"),
                        "status": "error",
                        "reason": f"mutation target {target_id} is not selected",
                        "duration_seconds": 0.0,
                        "validation": {},
                        "diff": None,
                        "signature": None,
                    }
                else:
                    record = apply_mutation_record(target_record, spec, tools, deadline)
                mutation_records.append(record)
                if record["status"] == "killed":
                    log(
                        f"formal-differential-fuzzing: mutation {mid}: killed "
                        f"(official_decoder={record['validation'].get('official_decoder')}, "
                        f"duration={record['duration_seconds']}s)"
                    )
                else:
                    log(
                        f"formal-differential-fuzzing: mutation {mid}: {record['status']} "
                        f"({record['reason']})",
                        error=True,
                    )
                if record["status"] != "killed":
                    overall_failed = True
                if time.monotonic() >= deadline:
                    overall_failed = True
                    log("formal-differential-fuzzing: global wall budget exhausted during mutations", error=True)
                    break
            mul_mutation = next(
                (
                    spec
                    for spec in mutation_specs.values()
                    if spec.get("kind") == "interpreter" and spec.get("hook") == "mul-as-add"
                ),
                None,
            )
            if mul_mutation is not None and time.monotonic() < deadline:
                target = mul_mutation.get("target", {})
                seed_value = target.get("seed") if target.get("kind") == "seed" else None
                entries_by_seed = catalog_entries_by_seed(catalog)
                if seed_value in entries_by_seed:
                    seed_entry = entries_by_seed[seed_value]
                    conditions: list[str] = []
                    contract = load_contract(
                        script_dir, seed_entry["coverage_contract"], conditions
                    )
                    if contract is None:
                        minimization_record = {
                            "status": "failed",
                            "seed": seed_value,
                            "mutation": mul_mutation["id"],
                            "error": "; ".join(conditions),
                        }
                        overall_failed = True
                    else:
                        minimization_record = _run_minimization(
                            seed_entry,
                            mul_mutation,
                            contract,
                            tools,
                            deadline,
                            output_dir,
                        )
                        if minimization_record["status"] == "passed":
                            minimized_path = output_dir / "minimized-self-test.zom"
                            safe_output.write_text_atomic(
                                minimized_path, minimization_record["minimized_source"]
                            )
                            if minimization_record["reduction_lines"] <= 0:
                                minimization_record["status"] = "failed"
                                minimization_record["error"] = "minimization did not reduce source lines"
                                overall_failed = True
                            else:
                                matching = [
                                    metadata
                                    for metadata in regressions
                                    if metadata.get("minimized_from_seed") == seed_value
                                    and metadata.get("mutation") == mul_mutation["id"]
                                ]
                                if matching:
                                    checked_in = (
                                        script_dir
                                        / "regression"
                                        / matching[0]["source"]
                                    ).read_text(encoding="ascii")
                                    if checked_in != minimization_record["minimized_source"]:
                                        minimization_record["status"] = "failed"
                                        minimization_record["error"] = (
                                            "minimized output does not match checked-in regression"
                                        )
                                        overall_failed = True
                                minimization_record.pop("minimized_source", None)
                                log(
                                    f"formal-differential-fuzzing: minimization {mul_mutation['id']} "
                                    f"passed (before_lines={minimization_record['before_lines']}, "
                                    f"after_lines={minimization_record['after_lines']}, "
                                    f"attempts={minimization_record['attempts']}, "
                                    f"duration={minimization_record['duration_seconds']}s)"
                                )
                        else:
                            overall_failed = True
                        if minimization_record["status"] != "passed":
                            log(
                                f"formal-differential-fuzzing: minimization failed: "
                                f"{minimization_record.get('error', '')}",
                                error=True,
                            )
                        minimization_record.pop("minimized_source", None)
                else:
                    minimization_record = {
                        "status": "failed",
                        "seed": seed_value,
                        "mutation": mul_mutation["id"],
                        "error": "mul-as-add target seed is not selected",
                    }
                    overall_failed = True
            elif mul_mutation is None:
                minimization_record = {
                    "status": "failed",
                    "error": "mutation suite lacks mul-as-add interpreter hook",
                }
                overall_failed = True
    if time.monotonic() >= deadline:
        overall_failed = True
        log("formal-differential-fuzzing: global wall budget exhausted", error=True)
    duration_seconds = round(time.time() - run_started, 3)
    mutation_totals = {"killed": 0, "survived": 0, "error": 0}
    for record in mutation_records:
        status = record.get("status")
        if status in mutation_totals:
            mutation_totals[status] += 1
        else:
            mutation_totals["error"] += 1
    total_steps = 0
    total_deinit = 0
    for record in ordered_unit_records:
        observed = (record.get("coverage") or {}).get("observed") if record.get("coverage") else None
        if observed:
            total_steps += observed.get("steps", 0)
            total_deinit += observed.get("deinitialize_count", 0)
    manifest_path = repo_root / "tests" / "formal" / "assurance-manifest.json"
    receipt = {
        "contract": "zom-assurance-run",
        "status": "failed" if overall_failed else "passed",
        "tier": tier_name,
        "layer": "Layer 3b",
        "stage": "Stage 2c",
        "mutation_requested": mutation_requested,
        "seed_count": sum(1 for unit in units if unit["kind"] == "seed"),
        "regression_count": sum(1 for unit in units if unit["kind"] == "regression"),
        "started_utc": started_utc,
        "duration_seconds": duration_seconds,
        "wall_budget_seconds": budget,
        "workers": workers,
        "manifest_sha256": sha256_file(manifest_path),
        "rfc0067_level4_binding": "OPEN",
        "tools": _tool_identity(tools, repo_root, sha256_file(manifest_path)),
        "bounds": {
            "max_steps": bundle["bounds"]["max_steps"],
            "max_stack_depth": bundle["bounds"]["max_stack_depth"],
            "max_allocations": bundle["bounds"]["max_allocations"],
            "max_output_bytes": bundle["bounds"]["max_output_bytes"],
        },
        "tcb": {
            "summary": [
                "Trusted: Python 3 reference decoder and machine, deterministic integer-seed generator and ownership model, zomc built with locked LLVM 22.1.8, cc linker, and runtime assets entry.o and libruntime.a.",
                "Generated programs avoid OPEN boundaries: signed overflow policy, nontrivial user deinit, dynamic drop thunks, RFC 0070 globals and module initializers, multi-module symbols, generic instances, closures, FFI, float, char, str, and slice.",
                "Every generated seed and checked-in regression is decoded by the independent Built MIR decoder and validated by tests/tools/decode-built-mir.py before the three-way oracle.",
                "Stage 2c Alive2 admission checks only manifest-whitelisted pure small functions, filters excluded functions out before calling alive-tv, and fails closed on any Summary count mismatch, independent Timeout or timed out message, ERROR line, missing Summary, or zero correct transformations.",
            ],
            "open_boundaries": [
                "signed integer overflow language policy remains OPEN and fail closed",
                "nontrivial user deinit and dynamic drop thunks remain OPEN and fail closed",
                "RFC 0070 globals, module initializers, and multi-module symbols remain OPEN and fail closed",
            ],
        },
        "repository": _repository_identity(repo_root),
        "summary": {
            "units": len(ordered_unit_records),
            "seeds": sum(1 for unit in units if unit["kind"] == "seed"),
            "regressions": sum(1 for unit in units if unit["kind"] == "regression"),
            "passed": sum(1 for record in ordered_unit_records if record["status"] == "passed"),
            "failed": sum(1 for record in ordered_unit_records if record["status"] == "failed"),
            "unknown": sum(1 for record in ordered_unit_records if record["status"] == "unknown"),
            "error": sum(1 for record in ordered_unit_records if record["status"] == "error"),
            "total_steps": total_steps,
            "total_deinitializations": total_deinit,
            "mutations_killed": mutation_totals["killed"],
            "mutations_survived": mutation_totals["survived"],
            "mutations_error": mutation_totals["error"],
            "minimization": minimization_record,
        },
        "units": ordered_unit_records,
        "mutations": mutation_records,
        "minimization": minimization_record,
    }
    receipt_path = _write_receipt(safe_output, receipt)
    print(f"receipt: {receipt_path}")
    if overall_failed:
        log(
            "formal-differential-fuzzing: run FAILED "
            f"(units={len(ordered_unit_records)}, "
            f"seeds={receipt['summary']['seeds']}, "
            f"mutations_killed={mutation_totals['killed']}, "
            f"mutations_survived={mutation_totals['survived']}, "
            f"mutations_error={mutation_totals['error']}, "
            f"duration={duration_seconds}s)",
            error=True,
        )
        return 1
    print(
        f"formal-differential-fuzzing: run passed "
        f"(units={len(ordered_unit_records)}, seeds={receipt['summary']['seeds']}, "
        f"mutations_killed={mutation_totals['killed']}, "
        f"duration={duration_seconds}s)"
    )
    return 0


def replay_command(script_dir: Path, repo_root: Path, args: list[str]) -> int:
    return replay.replay_command(sys.modules[__name__], script_dir, repo_root, args)

def minimize_command(script_dir: Path, repo_root: Path, args: list[str]) -> int:
    seed: Optional[int] = None
    mutation_id = ""
    index = 0
    while index < len(args):
        argument = args[index]
        if argument == "--seed" and index + 1 < len(args):
            seed = _parse_positive_int(args[index + 1])
            if seed is None:
                log("formal-differential-fuzzing: --seed must be a positive integer", error=True)
                return 2
            index += 2
        elif argument.startswith("--seed="):
            seed = _parse_positive_int(argument.split("=", 1)[1])
            if seed is None:
                log("formal-differential-fuzzing: --seed must be a positive integer", error=True)
                return 2
            index += 1
        elif argument == "--mutation" and index + 1 < len(args):
            mutation_id = args[index + 1]
            index += 2
        elif argument.startswith("--mutation="):
            mutation_id = argument.split("=", 1)[1]
            index += 1
        else:
            log(f"formal-differential-fuzzing: unknown minimize option: {argument}", error=True)
            usage()
            return 2
    if seed is None or not mutation_id:
        log("formal-differential-fuzzing: minimize requires --seed and --mutation", error=True)
        usage()
        return 2
    if verify_manifest(script_dir, repo_root) != 0:
        return 2
    tools, tool_rc = check_tools_for_minimize(repo_root)
    if tool_rc != 0 or tools is None:
        return 2
    catalog = load_catalog(script_dir)
    entries_by_seed = catalog_entries_by_seed(catalog)
    if seed not in entries_by_seed:
        log(f"formal-differential-fuzzing: unknown seed: {seed}", error=True)
        return 2
    mutation_specs = load_mutations(script_dir)
    spec = mutation_specs.get(mutation_id)
    if spec is None:
        matches = [
            item
            for item in mutation_specs.values()
            if item.get("_filename") == f"{mutation_id}.json"
            or item.get("_filename") == mutation_id
        ]
        if len(matches) == 1:
            spec = matches[0]
    if spec is None:
        log(f"formal-differential-fuzzing: unknown mutation: {mutation_id}", error=True)
        return 2
    output_dir = tools["output_dir"]
    safe_output = tools["safe_output"]
    bundle = load_bundle(repo_root)
    try:
        safe_output.ensure_dir(output_dir / "logs")
    except pathsafe.OutputPathError as error:
        log(f"formal-differential-fuzzing: {error}", error=True)
        return 2
    conditions: list[str] = []
    entry = entries_by_seed[seed]
    contract = load_contract(script_dir, entry["coverage_contract"], conditions)
    if contract is None:
        for error in conditions:
            log(f"formal-differential-fuzzing: {error}", error=True)
        return 2
    budget_key = (
        "wall_budget_tier0_seconds" if "tier0" in entry["tiers"] else "wall_budget_tier1_seconds"
    )
    deadline = time.monotonic() + float(bundle["bounds"][budget_key])
    result = _run_minimization(entry, spec, contract, tools, deadline, output_dir)
    if result["status"] == "passed" and result.get("reduction_lines", 0) <= 0:
        result["status"] = "failed"
        result["error"] = "minimization did not reduce source lines"
        result.pop("minimized_source", None)
    if result["status"] != "passed":
        result.pop("minimized_source", None)
        summary_path = safe_output.write_text_atomic(
            output_dir / "minimization.json",
            json.dumps(result, indent=2, sort_keys=True, ensure_ascii=True) + "\n",
        )
        log(
            f"formal-differential-fuzzing: minimize FAILED: {result.get('error', '')}",
            error=True,
        )
        print(f"summary: {summary_path}")
        return 1
    minimized_source = result.pop("minimized_source")
    minimized_path = safe_output.write_text_atomic(
        output_dir / "minimized.zom", minimized_source
    )
    result["minimized_file"] = str(minimized_path)
    summary_path = safe_output.write_text_atomic(
        output_dir / "minimization.json",
        json.dumps(result, indent=2, sort_keys=True, ensure_ascii=True) + "\n",
    )
    print(
        f"formal-differential-fuzzing: minimize passed "
        f"(seed={seed}, mutation={spec['id']}, before_lines={result['before_lines']}, "
        f"after_lines={result['after_lines']}, before_functions={result['before_functions']}, "
        f"after_functions={result['after_functions']}, attempts={result['attempts']}, "
        f"duration={result['duration_seconds']}s)"
    )
    print(f"minimized: {minimized_path}")
    print(f"summary: {summary_path}")
    return 0


def list_command(script_dir: Path, repo_root: Path) -> int:
    if verify_manifest(script_dir, repo_root) != 0:
        return 2
    catalog = load_catalog(script_dir)
    for entry in sorted(catalog["entries"], key=lambda item: item["seed"]):
        tiers = ",".join(entry.get("tiers", []))
        tags = ",".join(entry.get("feature_tags", []))
        print(
            f"seed={entry['seed']}\tprofile={entry['profile']}\ttiers={tiers}\t"
            f"contract={entry['coverage_contract']}\texpected={entry['expected_mode']}\ttags={tags}"
        )
    for metadata in load_regressions(script_dir):
        print(
            f"regression={metadata['id']}\tsource={metadata['source']}\t"
            f"expected={metadata['expected_mode']}\tcontract={metadata['coverage_contract']}"
        )
    for mid, spec in sorted(load_mutations(script_dir).items()):
        print(
            f"mutation={mid}\tkind={spec.get('kind')}\t"
            f"fault_class={spec.get('fault_class')}\ttarget={json.dumps(spec.get('target'), sort_keys=True)}"
        )
    bundle = load_bundle(repo_root)
    for tier in ("tier0", "tier1"):
        config = bundle["alive2_admission"][tier]
        print(
            f"alive2_admission={tier}\tsource={config['source']}\t"
            f"entries={len(config['entries'])}\texcluded={len(config['excluded_functions'])}"
        )
    return 0


def alive2_check_command(script_dir: Path, repo_root: Path, args: list[str]) -> int:
    tier = ""
    index = 0
    while index < len(args):
        argument = args[index]
        if argument == "--tier" and index + 1 < len(args):
            tier = args[index + 1]
            index += 2
        elif argument.startswith("--tier="):
            tier = argument.split("=", 1)[1]
            index += 1
        else:
            log(f"formal-differential-fuzzing: unknown alive2-check option: {argument}", error=True)
            usage()
            return 2
    if tier not in ("tier0", "tier1"):
        log("formal-differential-fuzzing: alive2-check requires --tier tier0|tier1", error=True)
        return 2
    return admission.run_alive2_check(script_dir, repo_root, tier)


def main(argv: list[str]) -> int:
    if len(argv) < 3:
        usage()
        return 2
    script_dir = Path(argv[1]).resolve()
    repo_root = Path(argv[2]).resolve()
    args = argv[3:]
    if not args:
        usage()
        return 2
    command = args[0]
    rest = args[1:]
    try:
        if command == "list":
            return list_command(script_dir, repo_root)
        if command == "verify-manifest":
            return verify_manifest(script_dir, repo_root)
        if command == "run":
            return run_command(script_dir, repo_root, rest)
        if command == "replay":
            return replay_command(script_dir, repo_root, rest)
        if command == "minimize":
            return minimize_command(script_dir, repo_root, rest)
        if command == "alive2-check":
            return alive2_check_command(script_dir, repo_root, rest)
    except Exception as error:  # pragma: no cover - fail closed
        log(f"formal-differential-fuzzing: internal failure: {error}", error=True)
        return 1
    log(f"formal-differential-fuzzing: unknown subcommand: {command}", error=True)
    usage()
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
