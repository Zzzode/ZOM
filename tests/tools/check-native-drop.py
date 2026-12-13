#!/usr/bin/env python3
"""Verify destructor timing and multiplicity through the emitted native object."""

import argparse
from hashlib import sha256
from io import BytesIO
import re
import subprocess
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


def entry_parameters(record: BytesIO, filename: bytes) -> list[bytes]:
    # The fixture is a single source file. Canonical spans repeat its SourceFileKey
    # (ending in the framed filename) and two u64 byte offsets.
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


def entry_symbol(dump: str, filename: bytes, function_count: int, parameters: list[bytes]) -> str:
    records = FUNCTION_RECORD.findall(dump)
    ordinals = [int(index) for index, _, _ in records]
    if ordinals != list(range(function_count)) or "--- instance " in dump:
        raise ValueError("unexpected functions or instances in native drop fixture")

    entries = []
    for index, size, payload in records:
        data = bytes.fromhex(payload)
        if len(data) != int(size):
            raise ValueError("incorrect Built MIR function record size")
        record = BytesIO(data)
        read_frame(record)  # Canonical owner identity.
        kind = read_exact(record, 2)  # MirFunctionKind and DefinitionKind.
        if read_frame(record) == I32:
            if kind != b"\x02\x02" or entry_parameters(record, filename) != parameters:
                raise ValueError("native drop entry does not match its C driver ABI")
            entries.append(index)
    if len(entries) != 1:
        raise ValueError("expected one i32-returning function in native drop fixture")
    # LIR numbers concrete source functions in Built MIR order. That order can
    # change with the target's canonical identities.
    return f"zom.function.{entries[0]}"


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("zomc", type=Path)
    parser.add_argument("manifest", type=Path)
    parser.add_argument("cc")
    parser.add_argument("--package", required=True)
    parser.add_argument("--bin", required=True)
    parser.add_argument("--functions", required=True, type=int)
    parser.add_argument("--count-drops", action="store_true")
    args = parser.parse_args()
    manifest = args.manifest.resolve(strict=True)
    stem = args.bin.replace("_", "-")
    driver = manifest.parent / f"{stem}-driver.c"
    command = [str(args.zomc.resolve(strict=True)), "compile", "--manifest-path", str(manifest),
               "--package", args.package, "--bin", args.bin]
    parameters = [MUT_I32_POINTER] * (2 if args.count_drops else 1) + [I32]
    with tempfile.TemporaryDirectory(prefix="zom-native-drop-") as temporary:
        directory = Path(temporary)
        obj = directory / f"{stem}.o"
        exe = directory / stem
        dump = subprocess.check_output([*command, "--dump-mir"], cwd=directory, text=True)
        symbol = entry_symbol(dump, f"{stem}.zom".encode(), args.functions, parameters)
        subprocess.run(
            [*command, "--emit=binary", "-o", str(obj)], cwd=directory, check=True,
        )
        subprocess.run(
            [args.cc, "-std=c11", f'-DZOM_TEST_ENTRY_SYMBOL="{symbol}"', str(driver), str(obj),
             "-o", str(exe)],
            cwd=directory, check=True,
        )
        subprocess.run([str(exe)], cwd=directory, check=True)


if __name__ == "__main__":
    main()
