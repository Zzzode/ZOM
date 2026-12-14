#!/usr/bin/env python3
"""RFC 0021 O5: `zomc compile --emit=binary -o x.o` writes a native relocatable object.

Run only when the LLVM backend is built. Compiles each requested package bin,
then asserts the requested path holds an object in the host format. Every `--case manifest::package::bin` triple exercises
a distinct MIR -> LIR lowering slice:

- the scalar module-initializer (RFC 0021 KR2.4), and
- the boolean-conditional diamond `Function` (KR5.2 C1).

Every `--reject-case manifest::package::bin` triple exercises a shape the object
selector must fail closed on: the emission must exit non-zero and leave no output
object on disk. These pin the selector's fail-closed branches (a too-large
function count, an ambiguous caller pair, a non-leaf third function) so a future
change cannot silently start emitting an object for a shape outside a lowering
slice.

Every `--string-case manifest::package::bin::expected` triple additionally
verifies the emitted object's read-only data contains the expected UTF-8
bytes (followed by a NUL terminator).  This pins the string-literal-return slice
end to end: the compiler must copy the canonical bytes into a global constant,
not merely produce a page-aligned pointer whose low bits happen to match an exit
code.

`--incident-case` and `--instance-incident-case` triples set
`ZOM_FORCE_LIR_VERIFICATION_FAULT` and
`ZOM_FORCE_LIR_VERIFICATION_INSTANCE_FAULT` respectively. Both must exit
non-zero with the internal compiler-incident report and leave no object on
disk; the instance case additionally requires the package to contain a
monomorphized instance so the per-instance identity rail is exercised.

Cases run concurrently in a thread pool (`--jobs` workers, defaulting to
`min(8, cpu count)`): every case owns a temporary directory and a copied
environment. All case failures are collected and raised together
as one aggregated error instead of aborting at the first failure.
"""

from __future__ import annotations

import argparse
import os
import sys
import subprocess
import tempfile
from collections.abc import Callable
from concurrent.futures import ThreadPoolExecutor, as_completed
from functools import partial
from pathlib import Path

HOST_MAGIC = b"\xcf\xfa\xed\xfe" if sys.platform == "darwin" else b"\x7fELF"
READ_ONLY_SECTION = "__TEXT,__const" if sys.platform == "darwin" else ".rodata"


def emit_case(zomc: str, manifest: str, package: str, binary: str) -> None:
    resolved_manifest = str(Path(manifest).resolve(strict=True))
    with tempfile.TemporaryDirectory(prefix="zom-object-emission-") as temporary:
        work_directory = Path(temporary)
        output = work_directory / "out.o"
        result = subprocess.run(
            [
                zomc,
                "compile",
                "--manifest-path",
                resolved_manifest,
                "--package",
                package,
                "--bin",
                binary,
                "--emit",
                "binary",
                "-o",
                str(output),
            ],
            cwd=work_directory,
            env=dict(os.environ),
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            check=False,
        )
        if result.returncode != 0:
            raise RuntimeError(
                f"object emission failed for {package}: rc={result.returncode}\n{result.stdout}"
            )
        if not output.exists():
            raise RuntimeError(f"object emission for {package} reported success but wrote no file")
        data = output.read_bytes()
        if len(data) == 0:
            raise RuntimeError(f"object emission for {package} wrote an empty file")
        if data[:4] != HOST_MAGIC:
            raise RuntimeError(f"emitted object for {package} has the wrong object format: first bytes {data[:4]!r}")


def deterministic_case(zomc: str, manifest: str, package: str, binary: str) -> None:
    """Emit the object twice in independent processes and compare the bytes.

    Mono instance symbols and every canonical identity input are content
    derived, so two emissions from the same sources into different working
    directories must be byte-identical.
    """
    resolved_manifest = str(Path(manifest).resolve(strict=True))
    emitted = []
    for slot in range(2):
        with tempfile.TemporaryDirectory(prefix=f"zom-object-emission-det{slot}-") as temporary:
            output = Path(temporary) / "out.o"
            result = subprocess.run(
                [
                    zomc,
                    "compile",
                    "--manifest-path",
                    resolved_manifest,
                    "--package",
                    package,
                    "--bin",
                    binary,
                    "--emit",
                    "binary",
                    "-o",
                    str(output),
                ],
                cwd=Path(temporary),
                env=dict(os.environ),
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
                check=False,
            )
            if result.returncode != 0:
                raise RuntimeError(
                    f"deterministic emission {slot} failed for {package}: "
                    f"rc={result.returncode}\n{result.stdout}"
                )
            if not output.exists():
                raise RuntimeError(f"deterministic emission {slot} for {package} wrote no file")
            emitted.append(output.read_bytes())
    if emitted[0] != emitted[1]:
        raise RuntimeError(f"object bytes for {package} differ across two emissions")
    if len(emitted[0]) == 0 or emitted[0][:4] != HOST_MAGIC:
        raise RuntimeError(f"deterministic object for {package} is empty or has the wrong object format")


def string_case(
    zomc: str, objcopy: str, manifest: str, package: str, binary: str, expected: str
) -> None:
    """Emit an object and read the expected UTF-8 string from its data section."""
    resolved_manifest = str(Path(manifest).resolve(strict=True))
    with tempfile.TemporaryDirectory(prefix="zom-object-emission-str-") as temporary:
        work_directory = Path(temporary)
        output = work_directory / "out.o"
        result = subprocess.run(
            [
                zomc,
                "compile",
                "--manifest-path",
                resolved_manifest,
                "--package",
                package,
                "--bin",
                binary,
                "--emit",
                "binary",
                "-o",
                str(output),
            ],
            cwd=work_directory,
            env=dict(os.environ),
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            check=False,
        )
        if result.returncode != 0:
            raise RuntimeError(
                f"object emission failed for {package}: rc={result.returncode}\n{result.stdout}"
            )
        if not output.exists():
            raise RuntimeError(f"object emission for {package} reported success but wrote no file")

        section = work_directory / "section.bin"
        dump = subprocess.run(
            [objcopy, "--dump-section", f"{READ_ONLY_SECTION}={section}",
             str(output), str(work_directory / "copy.o")],
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            check=False,
        )
        if dump.returncode != 0:
            raise RuntimeError(
                f"extracting {READ_ONLY_SECTION} failed for {package}: "
                f"rc={dump.returncode}\n{dump.stdout}"
            )
        rodata = section.read_bytes()
        needle = expected.encode("utf-8") + b"\x00"
        if needle not in rodata:
            raise RuntimeError(
                f"{READ_ONLY_SECTION} for {package} missing expected string {expected!r}\n"
                f"rodata bytes: {bytes(rodata)!r}"
            )


def reject_case(zomc: str, manifest: str, package: str, binary: str) -> None:
    resolved_manifest = str(Path(manifest).resolve(strict=True))
    with tempfile.TemporaryDirectory(prefix="zom-object-emission-reject-") as temporary:
        work_directory = Path(temporary)
        output = work_directory / "out.o"
        result = subprocess.run(
            [
                zomc,
                "compile",
                "--manifest-path",
                resolved_manifest,
                "--package",
                package,
                "--bin",
                binary,
                "--emit",
                "binary",
                "-o",
                str(output),
            ],
            cwd=work_directory,
            env=dict(os.environ),
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            check=False,
        )
        if result.returncode == 0:
            raise RuntimeError(
                f"object emission for {package} unexpectedly succeeded on a fail-closed shape\n"
                f"{result.stdout}"
            )
        if output.exists():
            raise RuntimeError(
                f"object emission for {package} failed but left an output artifact on disk"
            )


def incident_case(zomc: str, manifest: str, package: str, binary: str) -> None:
    # RFC 0053: a forced LIR verification finding must abort emission through the
    # internal incident rail (phase ir + fingerprint), non-zero exit, and no
    # output object -- never an ordinary operational error string.
    resolved_manifest = str(Path(manifest).resolve(strict=True))
    with tempfile.TemporaryDirectory(prefix="zom-object-emission-incident-") as temporary:
        work_directory = Path(temporary)
        output = work_directory / "out.o"
        env = dict(os.environ)
        env["ZOM_FORCE_LIR_VERIFICATION_FAULT"] = "1"
        result = subprocess.run(
            [
                zomc,
                "compile",
                "--manifest-path",
                resolved_manifest,
                "--package",
                package,
                "--bin",
                binary,
                "--emit",
                "binary",
                "-o",
                str(output),
            ],
            cwd=work_directory,
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            check=False,
        )
        if result.returncode == 0:
            raise RuntimeError(
                f"forced LIR verification fault did not fail emission for {package}\n"
                f"{result.stdout}"
            )
        if output.exists():
            raise RuntimeError(
                f"LIR verification failure for {package} left an output artifact on disk"
            )
        if "internal compiler error" not in result.stdout or "phase: ir" not in result.stdout:
            raise RuntimeError(
                f"LIR verification failure was not routed to the internal incident rail\n"
                f"{result.stdout}"
            )


def instance_incident_case(zomc: str, manifest: str, package: str, binary: str) -> None:
    # RFC 0056: a finding injected against a real monomorphized instance must
    # take the same internal LirVerification incident rail as the structural
    # phase-boundary finding: non-zero exit, no output object, and no ordinary
    # operational error string.
    resolved_manifest = str(Path(manifest).resolve(strict=True))
    with tempfile.TemporaryDirectory(prefix="zom-object-emission-instance-") as temporary:
        work_directory = Path(temporary)
        output = work_directory / "out.o"
        env = dict(os.environ)
        env["ZOM_FORCE_LIR_VERIFICATION_INSTANCE_FAULT"] = "1"
        result = subprocess.run(
            [
                zomc,
                "compile",
                "--manifest-path",
                resolved_manifest,
                "--package",
                package,
                "--bin",
                binary,
                "--emit",
                "binary",
                "-o",
                str(output),
            ],
            cwd=work_directory,
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            check=False,
        )
        if result.returncode == 0:
            raise RuntimeError(
                f"forced per-instance LIR verification fault did not fail emission for {package}\n"
                f"{result.stdout}"
            )
        if output.exists():
            raise RuntimeError(
                f"per-instance LIR verification failure for {package} left an output artifact on disk"
            )
        if "internal compiler error" not in result.stdout or "phase: ir" not in result.stdout:
            raise RuntimeError(
                f"per-instance LIR verification failure was not routed to the internal incident rail\n"
                f"{result.stdout}"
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
    parser.add_argument("--llvm-objcopy", required=True)
    # Each case is "manifest::package::bin"; every case must emit an object in the host format.
    parser.add_argument("--case", action="append", required=True)
    # Each reject-case is "manifest::package::bin"; every one must fail closed
    # (non-zero exit, no output object) because its shape is outside every
    # lowering slice.
    parser.add_argument("--reject-case", action="append", default=[])
    # Each incident-case is "manifest::package::bin"; with the LIR verification
    # fault-injection hook set it must surface an internal incident with no
    # output object.
    parser.add_argument("--incident-case", action="append", default=[])
    # Each instance-incident-case is "manifest::package::bin" and must contain a
    # monomorphized instance; the per-instance fault-injection hook must route
    # through the same internal LIR verification rail and write no object.
    parser.add_argument("--instance-incident-case", action="append", default=[])
    # Each string-case is "manifest::package::bin::expected"; the emitted
    # object's read-only data must contain the expected UTF-8 bytes + NUL.
    parser.add_argument("--string-case", action="append", default=[])
    # Each deterministic-case is "manifest::package::bin"; the object emitted
    # in two independent processes must be byte-identical.
    parser.add_argument("--deterministic-case", action="append", default=[])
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
    for case in arguments.case:
        parts = case.split("::")
        if len(parts) != 3:
            raise RuntimeError(f"malformed --case (want manifest::package::bin): {case}")
        manifest, package, binary = parts
        tasks.append((f"emit {package}", partial(emit_case, zomc, manifest, package, binary)))

    for case in arguments.reject_case:
        parts = case.split("::")
        if len(parts) != 3:
            raise RuntimeError(f"malformed --reject-case (want manifest::package::bin): {case}")
        manifest, package, binary = parts
        tasks.append((f"reject {package}", partial(reject_case, zomc, manifest, package, binary)))

    for case in arguments.incident_case:
        parts = case.split("::")
        if len(parts) != 3:
            raise RuntimeError(f"malformed --incident-case (want manifest::package::bin): {case}")
        manifest, package, binary = parts
        tasks.append(
            (f"incident {package}", partial(incident_case, zomc, manifest, package, binary))
        )

    for case in arguments.instance_incident_case:
        parts = case.split("::")
        if len(parts) != 3:
            raise RuntimeError(
                f"malformed --instance-incident-case (want manifest::package::bin): {case}"
            )
        manifest, package, binary = parts
        tasks.append(
            (
                f"instance incident {package}",
                partial(instance_incident_case, zomc, manifest, package, binary),
            )
        )

    for case in arguments.string_case:
        parts = case.split("::")
        if len(parts) != 4:
            raise RuntimeError(
                f"malformed --string-case (want manifest::package::bin::expected): {case}"
            )
        manifest, package, binary, expected = parts
        tasks.append(
            (f"string {package}", partial(string_case, zomc, arguments.llvm_objcopy, manifest, package, binary, expected))
        )

    for case in arguments.deterministic_case:
        parts = case.split("::")
        if len(parts) != 3:
            raise RuntimeError(
                f"malformed --deterministic-case (want manifest::package::bin): {case}"
            )
        manifest, package, binary = parts
        tasks.append(
            (f"deterministic {package}",
             partial(deterministic_case, zomc, manifest, package, binary))
        )

    _run_parallel(arguments.jobs, tasks)
    print("zomc compile --emit=binary wrote a native ELF object for every case")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
