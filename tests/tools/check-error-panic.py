#!/usr/bin/env python3
"""Link the emitted object with the installed entry ABI and check the abort report."""

import signal
import subprocess
import sys
import tempfile
from pathlib import Path


def main() -> None:
    zomc, manifest, cc, archive = sys.argv[1:]
    with tempfile.TemporaryDirectory(prefix="zom-error-panic-") as directory:
        obj = Path(directory) / "module.o"
        program = Path(directory) / "program"
        subprocess.run(
            [zomc, "compile", "--manifest-path", manifest, "--package", "error_panic",
             "--bin", "error_panic", "--emit=binary", "-o", str(obj)],
            cwd=directory, check=True,
        )
        symbol = "___zom_panic" if sys.platform == "darwin" else "__zom_panic"
        imports = subprocess.check_output(["nm", "-u", obj], text=True)
        if symbol not in imports.split():
            raise RuntimeError(f"missing runtime import {symbol} in {imports}")
        flags = [] if sys.platform == "darwin" else ["-nostdlib", "-no-pie"]
        entry = Path(archive).with_name("entry.o")
        subprocess.run([cc, *flags, entry, obj, archive, "-o", program], cwd=directory, check=True)
        definitions = subprocess.check_output(["nm", program], text=True)
        if not any(line.split()[-2:] == ["T", symbol] for line in definitions.splitlines()):
            raise RuntimeError(f"runtime archive did not resolve {symbol}")
        result = subprocess.run([program], cwd=directory, capture_output=True, text=True)
        expected = (
            "panic(kind=forced_unwrap, file=main.zom, line=9, column=12, "
            "bytes=316..325, message=<none>, task=0)\n"
        )
        if result.returncode != -signal.SIGABRT or result.stdout or result.stderr != expected:
            raise RuntimeError(f"unexpected forced-unwrap result: {result}")


if __name__ == "__main__":
    main()
