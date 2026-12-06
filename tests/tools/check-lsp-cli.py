#!/usr/bin/env python3
"""Exercise LSP frame handling and lifecycle through the zomc stdio command."""

from __future__ import annotations

import argparse
import json
import os
import subprocess
import tempfile
from pathlib import Path


def frame(body: bytes) -> bytes:
    return f"Content-Length: {len(body)}\r\n\r\n".encode("ascii") + body


def message(method: str, **fields: object) -> bytes:
    return frame(json.dumps({"jsonrpc": "2.0", "method": method, **fields}).encode("utf-8"))


def responses(output: bytes) -> list[dict[str, object]]:
    decoded = []
    while output:
        header, delimiter, payload = output.partition(b"\r\n\r\n")
        prefix = b"Content-Length: "
        if not delimiter or not header.startswith(prefix):
            raise RuntimeError(f"LSP stdout contains an invalid frame header {header!r}")
        size = int(header[len(prefix) :])
        if not 0 < size <= len(payload):
            raise RuntimeError(f"LSP stdout contains a truncated frame of {size} bytes")
        decoded.append(json.loads(payload[:size]))
        output = payload[size:]
    return decoded


def run_lsp(
    zomc: Path, data: bytes, environment: dict[str, str]
) -> subprocess.CompletedProcess[bytes]:
    return subprocess.run(
        [str(zomc), "lsp"],
        input=data,
        env=environment,
        capture_output=True,
        timeout=30,
        check=False,
    )


def check_lifecycle(zomc: Path, environment: dict[str, str]) -> None:
    # This request crosses the server's read buffer boundary. The remaining
    # frames share the stream and the malformed JSON frame has a valid boundary.
    initialize = message("initialize", id="start", params={"initializationOptions": "x" * 20000})
    traffic = (
        initialize,
        message("initialized"),
        frame(b"{"),
        message("shutdown", id=2),
        message("exit"),
    )
    result = run_lsp(zomc, b"".join(traffic), environment)
    received = responses(result.stdout)
    expected = [
        {
            "jsonrpc": "2.0",
            "id": "start",
            "result": {"capabilities": {}, "serverInfo": {"name": "zomc"}},
        },
        {"jsonrpc": "2.0", "id": None, "error": {"code": -32700, "message": "parse error"}},
        {"jsonrpc": "2.0", "id": 2, "result": None},
    ]
    if result.returncode != 0 or received != expected:
        raise RuntimeError(
            f"LSP lifecycle failed (rc={result.returncode})\n"
            f"expected {expected!r}\nreceived {received!r}\nstderr {result.stderr!r}"
        )


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--zomc", type=Path, required=True)
    zomc = parser.parse_args().zomc.resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="zom-lsp-profile-") as temporary:
        environment = dict(os.environ)
        environment.setdefault("LLVM_PROFILE_FILE", str(Path(temporary) / "zomc-%p.profraw"))
        check_lifecycle(zomc, environment)
        for data, reason in (
            (message("exit"), b"exit-without-shutdown"),
            (b"Invalid header\r\n\r\n", b"malformed-frame"),
        ):
            result = run_lsp(zomc, data, environment)
            if result.returncode == 0 or result.stdout or reason not in result.stderr:
                raise RuntimeError(
                    f"LSP failed to reject {reason!r} (rc={result.returncode})\n"
                    f"stdout {result.stdout!r}\nstderr {result.stderr!r}"
                )
    print("zomc lsp stdio lifecycle passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
