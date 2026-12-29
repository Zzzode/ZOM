"""Process-group-safe subprocess execution for Stage 2c fuzzing."""

from __future__ import annotations

import os
import signal
import subprocess
from typing import Optional


def terminate_process_group(proc: subprocess.Popen) -> None:
    """Kill the whole process group of a timed-out child and reap it."""

    try:
        os.killpg(proc.pid, signal.SIGKILL)
    except (ProcessLookupError, OSError):
        try:
            proc.kill()
        except OSError:
            pass
    if proc.poll() is None:
        try:
            proc.wait(timeout=5.0)
        except subprocess.TimeoutExpired:
            try:
                proc.kill()
            except OSError:
                pass
            try:
                proc.wait(timeout=5.0)
            except subprocess.TimeoutExpired:
                pass


def run_command(
    command: list[str],
    *,
    cwd: Optional[str] = None,
    timeout: float,
    extra_env: Optional[dict[str, str]] = None,
    text: bool = False,
    encoding: Optional[str] = None,
    errors: Optional[str] = None,
) -> subprocess.CompletedProcess:
    env = os.environ.copy()
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    if extra_env:
        env.update(extra_env)
    kwargs: dict[str, object] = {
        "cwd": cwd,
        "env": env,
        "stdin": subprocess.DEVNULL,
        "stdout": subprocess.PIPE,
        "stderr": subprocess.PIPE,
        "start_new_session": True,
    }
    if text:
        kwargs["text"] = True
        kwargs["encoding"] = encoding or "utf-8"
        kwargs["errors"] = errors or "replace"
    proc = subprocess.Popen(command, **kwargs)
    try:
        stdout, stderr = proc.communicate(timeout=timeout)
    except subprocess.TimeoutExpired as error:
        terminate_process_group(proc)
        for stream in (proc.stdout, proc.stderr):
            if stream is not None and not stream.closed:
                try:
                    stream.close()
                except OSError:
                    pass
        raise subprocess.TimeoutExpired(
            command, timeout, output=error.output, stderr=error.stderr
        ) from None
    return subprocess.CompletedProcess(command, proc.returncode, stdout, stderr)
