#!/usr/bin/env python3
"""Verify destructor timing and multiplicity through the emitted native object."""

from hashlib import sha256
from io import BytesIO
import re
import subprocess
import sys
import tempfile
from pathlib import Path


TYPE_KEY = b"zom.semantic-type-key\0"
I32 = TYPE_KEY + b"\x01\x03"
MUT_I32_POINTER = TYPE_KEY + b"\x0d\x02" + sha256(I32).digest()
FUNCTION_RECORD = re.compile(r"^--- function (\d+) bytes (\d+) ---\n([0-9a-f]+)$", re.M)


def read_exact(record: BytesIO, size: int) -> bytes:
    data = record.read(size)
    if len(data) != size:
        raise ValueError("truncated Built MIR function record")
    return data


def read_size(record: BytesIO) -> int:
    return int.from_bytes(read_exact(record, 8), "big")


def read_frame(record: BytesIO) -> bytes:
    return read_exact(record, read_size(record))


def entry_parameters(record: BytesIO) -> list[bytes]:
    # The fixture is a single source file. Canonical spans repeat its SourceFileKey
    # (ending in the framed filename) and two u64 byte offsets.
    filename = b"discarded-drop.zom"
    path_end = len(filename).to_bytes(8, "big") + filename
    start = record.tell()
    end = record.getvalue().index(path_end, start) + len(path_end)
    source_key = read_exact(record, end - start)
    read_exact(record, 16)

    def skip_span() -> None:
        if read_exact(record, len(source_key)) != source_key:
            raise ValueError("unexpected source file key in Built MIR function record")
        read_exact(record, 16)

    for _ in range(read_size(record)):
        read_exact(record, 4)  # Scope ordinal.
        parent = read_exact(record, 1)
        if parent == b"\x01":
            read_exact(record, 4)
        elif parent != b"\x00":
            raise ValueError("invalid Built MIR scope parent tag")
        skip_span()

    parameters = []
    for _ in range(read_size(record)):
        read_exact(record, 4)  # Local ordinal.
        if read_exact(record, 1) != b"\x05":  # MirLocalKind::Parameter.
            break
        parameters.append(read_frame(record))
        read_exact(record, 4)  # Source scope ordinal.
        skip_span()
    return parameters


def fixture_compile(zomc: str | Path, manifest: Path) -> list[str]:
    return [str(zomc), "compile", "--manifest-path", str(manifest), "--package", "phase_b_closeout",
            "--bin", "discarded_drop"]


def entry_symbol(zomc: str | Path, manifest: Path, directory: Path,
                 target: str | None = None) -> str:
    command = [*fixture_compile(zomc, manifest), "--dump-mir"]
    if target:
        command.extend(["--target", target])
    dump = subprocess.check_output(command, cwd=directory, text=True)
    records = FUNCTION_RECORD.findall(dump)
    if [int(index) for index, _, _ in records] != [0, 1, 2] or "--- instance " in dump:
        raise ValueError("expected three concrete source functions in the discarded-drop fixture")

    entries = []
    for index, size, payload in records:
        data = bytes.fromhex(payload)
        if len(data) != int(size):
            raise ValueError("incorrect Built MIR function record size")
        record = BytesIO(data)
        read_frame(record)  # Canonical owner identity.
        kind = read_exact(record, 2)  # MirFunctionKind and DefinitionKind.
        if read_frame(record) == I32:
            if kind != b"\x02\x02" or entry_parameters(record) != [MUT_I32_POINTER, I32]:
                raise ValueError("expected a free function with ABI (*mut i32, i32) -> i32")
            entries.append(index)
    if len(entries) != 1:
        raise ValueError("expected one i32-returning function in the discarded-drop fixture")
    # LIR numbers concrete source functions in Built MIR order. That order can
    # change with the target's canonical identities.
    return f"zom.function.{entries[0]}"


def main(zomc: str, manifest: str, cc: str) -> None:
    package = Path(manifest).resolve(strict=True)
    driver = package.parent / "discarded-drop-driver.c"
    with tempfile.TemporaryDirectory(prefix="zom-discarded-drop-") as temporary:
        directory = Path(temporary)
        obj = directory / "discarded-drop.o"
        exe = directory / "discarded-drop"
        symbol = entry_symbol(zomc, package, directory)
        subprocess.run(
            [*fixture_compile(zomc, package), "--emit=binary", "-o", str(obj)],
            cwd=directory, check=True,
        )
        subprocess.run(
            [cc, "-std=c11", f'-DZOM_TEST_ENTRY_SYMBOL="{symbol}"', str(driver), str(obj),
             "-o", str(exe)],
            cwd=directory, check=True,
        )
        subprocess.run([str(exe)], cwd=directory, check=True)


if __name__ == "__main__":
    main(*sys.argv[1:])
