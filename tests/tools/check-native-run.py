#!/usr/bin/env python3
"""RFC 0043 O5/KR5.4: `zomc run` executes an entry-compatible native program.

Run only when the LLVM backend is built. A program with a supported entry
lowers to the hosted `zom.module_init(i32, ptr, ptr) -> i32` ABI, links against
the platform CRT and libc, and executes through the runtime entry object. The
process status reflects the program's result. The boolean-conditional diamond
fixture has a parameterized function and exercises object-only rejection.

One or more positive programs are named with repeated
``--run-case manifest::package::binary::exit-code`` entries; the script asserts
each one runs with its exact exit code. Object-only reject cases are named with
repeated ``--reject-case manifest::package::binary`` entries; the script asserts
each one fails closed. Cross-target reject cases are named with repeated
``--target-reject-case manifest::package::binary`` entries; the script asserts
``zomc run --target <cross>`` exits non-zero and reports a
target rejection before any artifact is built.

Cases run concurrently in a thread pool (`--jobs` workers, defaulting to
`min(8, cpu count)`): every case owns a temporary directory and a copied
environment, and zomc's only shared write is the PID-keyed run root, so no case
shares state with another. All case failures are collected and raised together
as one aggregated error instead of aborting at the first failure.
"""

from __future__ import annotations

import argparse
import os
import platform
import re
import subprocess
import sys
import tempfile
from collections.abc import Callable
from concurrent.futures import ThreadPoolExecutor, as_completed
from functools import partial
from pathlib import Path

ANSI = re.compile(r"\x1b\[[0-9;]*m")
LINK_FAILED = "Native linking or publication failed."
ENTRY_UNAVAILABLE = "no supported entry function lowers to the reserved"
TARGET_REJECT_TRIPLE = (
    "aarch64-apple-darwin"
    if sys.platform == "linux" and platform.machine() == "aarch64"
    else "aarch64-unknown-linux-gnu"
)
TARGET_REJECT_TEXT = "Cannot execute target"


def run(
    zomc: str,
    manifest: str,
    package: str,
    binary: str,
    target: str | None = None,
    extra_args: list[str] | None = None,
) -> tuple[int, str]:
    resolved_manifest = str(Path(manifest).resolve(strict=True))
    command = [
        zomc,
        "run",
    ]
    # Experimental feature gates must precede the package selection arguments so
    # they are in effect for the whole compilation.
    if extra_args:
        command.extend(extra_args)
    command.extend(
        [
            "--manifest-path",
            resolved_manifest,
            "--package",
            package,
            "--bin",
            binary,
        ]
    )
    if target is not None:
        command.extend(["--target", target])
    with tempfile.TemporaryDirectory(prefix="zom-native-run-") as temporary:
        result = subprocess.run(
            command,
            cwd=Path(temporary),
            env=dict(os.environ),
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            check=False,
        )
        return result.returncode, ANSI.sub("", result.stdout)


def parse_case(spec: str) -> tuple[str, str, str, int, list[str]]:
    parts = spec.split("::")
    if len(parts) not in (4, 5):
        raise ValueError(
            "run case must be manifest::package::binary::exit[::extra-arg], got: "
            f"{spec!r}"
        )
    manifest, package, binary, exit_text = parts[:4]
    # An optional fifth segment forwards one experimental gate (e.g.
    # `--experimental-captures`) to the `zomc run` invocation.
    extra_args = [parts[4]] if len(parts) == 5 and parts[4] else []
    return manifest, package, binary, int(exit_text), extra_args


def check_run_case(
    zomc: str,
    manifest: str,
    package: str,
    binary: str,
    expected_exit: int,
    extra_args: list[str] | None = None,
) -> None:
    """Assert one entry-compatible program runs with its exact exit code."""
    exit_code, output = run(zomc, manifest, package, binary, extra_args=extra_args)
    if LINK_FAILED in output:
        raise RuntimeError(f"native run reported a link failure:\nrc={exit_code}\n{output}")
    if exit_code != expected_exit:
        raise RuntimeError(
            f"native run exit mismatch for {package}: expected {expected_exit}, "
            f"got {exit_code}\n{output}"
        )


def check_reject_case(zomc: str, manifest: str, package: str, binary: str) -> None:
    """Assert one object-only program fails closed instead of executing.

    An object-only module fails the native entry check or an earlier
    native artifact step.
    """
    exit_code, output = run(zomc, manifest, package, binary)
    failed_closed = LINK_FAILED in output or ENTRY_UNAVAILABLE in output
    if exit_code == 0 and not failed_closed:
        raise RuntimeError(
            "object-only program unexpectedly ran instead of failing closed:"
            f"\nrc={exit_code}\n{output}"
        )


def check_panic_case(
    zomc: str, manifest: str, package: str, binary: str, source_name: str
) -> None:
    """Check the published program's runtime record and exit status."""
    exit_code, output = run(zomc, manifest, package, binary)
    expected = (
        f"zom: panic: forced-unwrap: {source_name}:9:12: "
        "residual = <panic payload unavailable>"
    )
    if exit_code != 101 or output != expected + "\n":
        raise RuntimeError(f"expected a forced-unwrap panic exit, got {exit_code}:\n{output}")


SIGNAL_MANIFEST = """[package]
name = "signal_run"
version = "1.0.0"
edition = "2026"

[[bin]]
name = "signal_run"
path = "src/main.zom"
"""

SIGNAL_SOURCE = """extern "C" {
  fn abort();
}

fn main() -> i32 {
  unsafe { abort() };
  return 0;
}
"""


def check_signal_run(zomc: str) -> None:
    """Assert a signal-terminated program is reported as a native run error."""
    with tempfile.TemporaryDirectory(prefix="zom-signal-run-") as temporary:
        root = Path(temporary)
        (root / "src").mkdir()
        (root / "Zom.toml").write_text(SIGNAL_MANIFEST, encoding="utf-8")
        (root / "src" / "main.zom").write_text(SIGNAL_SOURCE, encoding="utf-8")
        result = subprocess.run(
            [
                zomc,
                "run",
                "--manifest-path",
                str(root / "Zom.toml"),
                "--package",
                "signal_run",
                "--bin",
                "signal_run",
                "-O0",
            ],
            cwd=root,
            env=dict(os.environ),
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            check=False,
        )
        output = ANSI.sub("", result.stdout)
        expected = "Published executable was terminated by signal 6."
        if result.returncode == 0 or expected not in output:
            raise RuntimeError(
                f"signal-terminated program was not reported as a native run error:\n"
                f"rc={result.returncode}\n{output}"
            )


def check_target_reject_case(zomc: str, manifest: str, package: str, binary: str) -> None:
    """Assert a cross-target run is rejected before any artifact is built."""
    exit_code, output = run(zomc, manifest, package, binary, target=TARGET_REJECT_TRIPLE)
    if exit_code == 0:
        raise RuntimeError(
            f"cross-target run for {package} unexpectedly exited 0:\n{output}"
        )
    if TARGET_REJECT_TEXT not in output:
        raise RuntimeError(
            f"cross-target run for {package} did not report a target rejection:"
            f"\nrc={exit_code}\n{output}"
        )


def _run_parallel(jobs: int, tasks: list[tuple[str, Callable[[], None]]]) -> None:
    """Run case callables in a thread pool, raising one error for all failures.

    subprocess.run waits release the GIL, so a thread pool overlaps case wall
    time without multiprocessing overhead. Every failure is collected so a
    single run reports every broken case instead of only the first.
    """
    failures: list[str] = []
    with ThreadPoolExecutor(max_workers=jobs) as executor:
        futures = {executor.submit(callable_): label for label, callable_ in tasks}
        for future in as_completed(futures):
            label = futures[future]
            try:
                future.result()
            except Exception as error:  # noqa: BLE001 - aggregate every case failure
                failures.append(f"{label}: {error}")
    if failures:
        raise RuntimeError(
            f"{len(failures)} of {len(tasks)} cases failed:\n" + "\n---\n".join(failures)
        )


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--zomc", required=True)
    parser.add_argument(
        "--run-case",
        action="append",
        required=True,
        metavar="manifest::package::binary::exit",
        help="Entry-compatible program and its expected exit code; repeatable.",
    )
    parser.add_argument(
        "--reject-case",
        action="append",
        required=True,
        default=[],
        metavar="manifest::package::binary",
        help="Object-only program that zomc run must reject; repeatable.",
    )
    parser.add_argument(
        "--target-reject-case",
        action="append",
        required=False,
        default=[],
        metavar="manifest::package::binary",
        help="Program that zomc run must reject for a cross target; repeatable.",
    )
    parser.add_argument(
        "--panic-case",
        action="append",
        required=False,
        default=[],
        metavar="manifest::package::binary::source-file",
        help="Program that must reach the runtime forced-unwrap panic entry; repeatable.",
    )
    parser.add_argument(
        "--signal-run",
        action="store_true",
        help="Assert a signal-terminated program reports the native signal error.",
    )
    parser.add_argument(
        "--jobs",
        type=int,
        default=min(8, os.cpu_count() or 1),
        help="parallel case workers (default: min(8, cpu count))",
    )
    arguments = parser.parse_args()
    zomc = str(Path(arguments.zomc).resolve(strict=True))

    # Parse every spec before running anything so a malformed command line
    # fails fast without starting the pool.
    tasks: list[tuple[str, Callable[[], None]]] = []
    for spec in arguments.run_case:
        manifest, package, binary, expected_exit, extra_args = parse_case(spec)
        tasks.append(
            (
                f"run {package}",
                partial(
                    check_run_case,
                    zomc,
                    manifest,
                    package,
                    binary,
                    expected_exit,
                    extra_args,
                ),
            )
        )
    for spec in arguments.reject_case:
        parts = spec.split("::")
        if len(parts) != 3:
            raise ValueError(f"reject case must be manifest::package::binary, got: {spec!r}")
        manifest, package, binary = parts
        tasks.append((f"reject {package}", partial(check_reject_case, zomc, manifest, package, binary)))
    for spec in arguments.target_reject_case:
        parts = spec.split("::")
        if len(parts) != 3:
            raise ValueError(
                f"target-reject case must be manifest::package::binary, got: {spec!r}"
            )
        manifest, package, binary = parts
        tasks.append(
            (
                f"target-reject {package}",
                partial(check_target_reject_case, zomc, manifest, package, binary),
            )
        )
    for spec in arguments.panic_case:
        parts = spec.split("::")
        if len(parts) != 4:
            raise ValueError(
                f"panic case must be manifest::package::binary::source-file, got: {spec!r}"
            )
        manifest, package, binary, source_name = parts
        tasks.append(
            (
                f"panic {package}",
                partial(check_panic_case, zomc, manifest, package, binary, source_name),
            )
        )

    if arguments.signal_run:
        tasks.append(("signal run", partial(check_signal_run, zomc)))

    _run_parallel(arguments.jobs, tasks)
    print("zomc run executed every entry-compatible program and rejected every object-only program")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
