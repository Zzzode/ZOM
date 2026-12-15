#!/usr/bin/env python3
"""Exercise package selection, diagnostics, and output through the real CLI."""

from __future__ import annotations

import argparse
import json
import re
import subprocess
import tempfile
import time
from pathlib import Path


ANSI = re.compile(r"\x1b\[[0-9;]*m")


def check_diagnostic(zomc: str, cwd: Path, arguments: list[str], marker: str) -> None:
    result = subprocess.run(
        [zomc, "compile", *arguments],
        cwd=cwd,
        capture_output=True,
        text=True,
        check=False,
        timeout=30,
    )
    output = ANSI.sub("", result.stderr)
    if result.returncode == 0 or result.stdout or marker not in output:
        raise RuntimeError(f"expected a diagnostic containing {marker!r}\n{result.stdout}{output}")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--zomc", required=True)
    parsed = parser.parse_args()
    zomc = str(Path(parsed.zomc).resolve(strict=True))

    for arguments in (["--check", "--dump-ast"], ["--dump-ast", "--check"]):
        result = subprocess.run(
            [zomc, "compile", *arguments],
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            check=False,
        )
        output = ANSI.sub("", result.stdout)
        expected = "Cannot combine --check with an output selector."
        if result.returncode == 0 or expected not in output:
            raise RuntimeError(
                "check/output conflict did not fail with the expected diagnostic:"
                f"\n{output}"
            )

    cases = {
        "manifest-not-found": ["--package", "app", "--lib"],
        "invalid-manifest-path": [
            "--package",
            "app",
            "--lib",
            "--manifest-path",
            "Other.toml",
        ],
        "missing-package-selection": ["--lib"],
        "duplicate-package-selection": [
            "--package",
            "app",
            "--package",
            "other",
            "--lib",
        ],
        "missing-target-selection": ["--package", "app"],
        "duplicate-target-selection": ["--package", "app", "--lib", "--lib"],
        "positional-source-argument": ["main.zom"],
        "invalid-feature-list": [
            "--package",
            "app",
            "--lib",
            "--features",
            "a,,b",
        ],
        "conflicting-lock-mode": [
            "--package",
            "app",
            "--lib",
            "--locked",
            "--update-lock",
        ],
        "unknown-target-profile": [
            "--package",
            "app",
            "--lib",
            "--target",
            "missing",
        ],
        "invalid-panic-strategy": [
            "--package",
            "app",
            "--lib",
            "--panic",
            "explode",
        ],
    }

    with tempfile.TemporaryDirectory(prefix="zom-invocation-") as temporary:
        cwd = Path(temporary)
        for issue, arguments in cases.items():
            result = subprocess.run(
                [zomc, "compile", *arguments],
                cwd=cwd,
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
                check=False,
            )
            output = ANSI.sub("", result.stdout)
            expected = f"error: operational failure [package-invocation]: {issue}"
            if result.returncode == 0 or expected not in output:
                raise RuntimeError(
                    f"{issue}: expected failing {expected!r}, got rc={result.returncode}:\n{output}"
                )
            if temporary in output or "main.zom" in output or "Other.toml" in output:
                raise RuntimeError(f"{issue}: diagnostic leaked rejected input: {output}")

        # Target selection precedes manifest discovery. Without a source span,
        # the CLI reports the operational form of the capability failure.
        output_path = cwd / "unwind.o"
        common = ["--package", "app", "--lib", "-o", str(output_path), "--panic"]
        check_diagnostic(zomc, cwd, [*common, "unwind"],
                         "error: operational failure [target]: panic-unwind-unsupported")
        if output_path.exists():
            raise RuntimeError("unwind rejection published an artifact")
        check_diagnostic(zomc, cwd, [*common, "abort"], "manifest-not-found")

        workspace = cwd / "workspace"
        invocation = cwd / "invocation"
        workspace.mkdir()
        invocation.mkdir()
        manifest = workspace / "Zom.toml"
        manifest_text = (
            '[package]\nname = "isolation"\nversion = "0.0.0"\n'
            'edition = "2026"\n\n[lib]\nname = "isolation"\npath = "main.zom"\n'
        )
        manifest.write_text(manifest_text, encoding="utf-8")
        source = workspace / "main.zom"
        source.write_text(
            "let value: i32 = 1;\n"
            "fn identity<T>(input: T) -> T { return input; }\n"
            "fn scalar() -> i32 { return identity(41); }\n",
            encoding="utf-8",
        )
        package = ["--manifest-path", str(manifest), "--package", "isolation"]
        selection = [*package, "--lib", "--target", "host"]
        ast_output = invocation / "inspection.json"
        written = subprocess.run(
            [zomc, "compile", *selection, "--dump-ast", "--ast-format", "json",
             "-o", str(ast_output)],
            cwd=invocation,
            capture_output=True,
            text=True,
            check=False,
            timeout=30,
        )
        if written.returncode or written.stdout or not ast_output.is_file():
            raise RuntimeError(
                "selected package AST was not written to the output file"
                f"\n{written.stdout}{written.stderr}"
            )
        ast = json.loads(ast_output.read_text(encoding="utf-8"))
        if ast["format"] != "zom.ast.json" or not any(
            node["kind"] in {"BindingPattern", "IdentifierPattern"}
            and node["fields"]["name"] == "value"
            for node in ast["nodes"]
        ):
            raise RuntimeError("AST output is missing the selected package's declaration")

        built = subprocess.run(
            [zomc, "build", *selection],
            cwd=invocation,
            capture_output=True,
            text=True,
            check=False,
            timeout=30,
        )
        if built.returncode:
            raise RuntimeError(f"selected package did not build\n{built.stdout}{built.stderr}")

        for option, filename, marker in (
            ("--dump-hir", "main.hir.txt", "zom.hir"),
            ("--dump-mir", "main.mir.txt", "--- instance "),
        ):
            result = subprocess.run(
                [zomc, "compile", *selection, option, "-o", "."],
                cwd=invocation,
                capture_output=True,
                text=True,
                check=False,
                timeout=30,
            )
            artifact = invocation / filename
            if result.returncode or result.stdout or not artifact.is_file():
                raise RuntimeError(
                    f"{option} did not emit the selected package\n{result.stdout}{result.stderr}"
                )
            if marker not in artifact.read_text(encoding="utf-8"):
                raise RuntimeError(f"{filename} is missing {marker!r}")

        (workspace / "snapshot-padding.bin").write_bytes(bytes(8 * 1024 * 1024))

        process = subprocess.Popen(
            [
                zomc,
                "compile",
                "--manifest-path",
                str(workspace / "Zom.toml"),
                "--package",
                "isolation",
                "--lib",
                "--dump-dispatch",
            ],
            cwd=invocation,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
        )
        polluted_invocation = False
        while process.poll() is None:
            polluted_invocation = polluted_invocation or any(invocation.glob(".zc-tmp.*"))
            time.sleep(0.001)
        output, _ = process.communicate(timeout=30)
        normalized_output = ANSI.sub("", output)
        expected_boundary = "Verified checked dispatch facts are unavailable."
        if process.returncode == 0 or expected_boundary not in normalized_output:
            raise RuntimeError(
                "source snapshot isolation did not reach the fail-closed signature boundary:"
                f"\n{normalized_output}"
            )
        if polluted_invocation:
            raise RuntimeError("source snapshot staging polluted the invocation directory")
        if any(cwd.glob(".zc-tmp.*")):
            raise RuntimeError("source snapshot staging was not cleaned after compilation")

        (workspace / "snapshot-padding.bin").unlink()
        check_diagnostic(zomc, invocation, [*package, "--bin", "missing"], "unknown-target")

        (workspace / "reserved.zom").write_text(
            "fn main() -> i32 { return 0; }\n", encoding="utf-8"
        )
        manifest.write_text(
            manifest_text + '\n[[bin]]\nname = "core"\npath = "reserved.zom"\n',
            encoding="utf-8",
        )
        check_diagnostic(zomc, invocation, [*package, "--bin", "core"], "ZOM3027")

        manifest.write_text("[package\n", encoding="utf-8")
        check_diagnostic(zomc, invocation, selection, "ZOM7001")
        manifest.write_text(
            manifest_text.replace('edition = "2026"', 'edition = "9999"'),
            encoding="utf-8",
        )
        check_diagnostic(zomc, invocation, selection, "unsupported-edition")
        manifest.write_text(manifest_text, encoding="utf-8")
        source.write_text("fn read() -> i32 { return missing_name; }\n", encoding="utf-8")
        check_diagnostic(zomc, invocation, [*selection, "--check"], "missing_name")

    print("package invocation, output, and operational failure checks passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
