"""Strict output-tree path validation for Stage 2c differential fuzzing."""

from __future__ import annotations

import os
from pathlib import Path
import tempfile
from typing import Union

PathLike = Union[str, Path]


class OutputPathError(RuntimeError):
    """Raised when an output path is not safely contained in the output root."""


def _canonical(path: PathLike) -> Path:
    return Path(os.path.realpath(os.path.abspath(os.fspath(path))))


def _within(path: Path, root: Path) -> bool:
    try:
        path.relative_to(root)
        return True
    except ValueError:
        return False


def _check_existing_node(path: Path, root: Path, repo_root: Path) -> None:
    if path.is_symlink():
        raise OutputPathError(f"output path component is a symbolic link: {path}")
    real = _canonical(path)
    if not _within(real, root):
        raise OutputPathError(f"output path escapes output directory: {path}")
    if _within(real, repo_root):
        raise OutputPathError(f"output path resolves inside repository: {path}")


def _preflight_tree(root: Path, repo_root: Path) -> None:
    stack = [root]
    while stack:
        current = stack.pop()
        _check_existing_node(current, root, repo_root)
        try:
            with os.scandir(current) as entries:
                for entry in entries:
                    path = Path(entry.path)
                    if entry.is_symlink():
                        raise OutputPathError(
                            f"output path component is a symbolic link: {path}"
                        )
                    real = _canonical(path)
                    if not _within(real, root):
                        raise OutputPathError(
                            f"output path escapes output directory: {path}"
                        )
                    if _within(real, repo_root):
                        raise OutputPathError(
                            f"output path resolves inside repository: {path}"
                        )
                    if entry.is_dir(follow_symlinks=False):
                        stack.append(path)
                    elif entry.is_file(follow_symlinks=False):
                        if entry.stat(follow_symlinks=False).st_nlink > 1:
                            raise OutputPathError(f"output path is a hard link: {path}")
        except OSError as error:
            raise OutputPathError(f"cannot inspect output directory {current}: {error}") from error


def resolve_output_root(output_env: str, repo_root: Path) -> Path:
    """Resolve and validate the output root strictly outside the repository."""

    if not output_env.strip():
        raise OutputPathError("ZOM_FORMAL_OUTPUT_DIR is not set")
    root = _canonical(output_env)
    repo = _canonical(repo_root)
    if _within(root, repo):
        raise OutputPathError("ZOM_FORMAL_OUTPUT_DIR must be outside the repository")
    if root.exists() and not root.is_dir():
        raise OutputPathError(f"ZOM_FORMAL_OUTPUT_DIR is not a directory: {root}")
    if root.exists():
        _preflight_tree(root, repo)
    return root


class SafeOutput:
    """Validates every output path component before creating or writing files."""

    def __init__(self, root: PathLike, repo_root: PathLike):
        self.root = _canonical(root)
        self.repo_root = _canonical(repo_root)
        if _within(self.root, self.repo_root):
            raise OutputPathError("output directory must be outside the repository")
        if self.root.is_symlink():
            raise OutputPathError(f"output directory is a symbolic link: {self.root}")
        if self.root.exists() and not self.root.is_dir():
            raise OutputPathError(f"output directory is not a directory: {self.root}")
        if self.root.exists():
            _preflight_tree(self.root, self.repo_root)

    def _check_target(self, target: PathLike, *, must_exist: bool = False) -> Path:
        raw = Path(os.path.abspath(os.fspath(target)))
        try:
            relative = raw.relative_to(self.root)
        except ValueError as error:
            raise OutputPathError(f"output path escapes output directory: {raw}") from error
        self._check_component(self.root, require_dir=True)
        current = self.root
        for part in relative.parts:
            if part in ("", ".", ".."):
                raise OutputPathError(f"invalid output path component: {part}")
            current = current / part
            if current.is_symlink():
                raise OutputPathError(f"output path component is a symbolic link: {current}")
            if os.path.lexists(current):
                self._check_component(current, require_dir=False)
            elif must_exist:
                raise OutputPathError(f"output path is missing: {current}")
        if os.path.lexists(raw):
            if raw.is_symlink():
                raise OutputPathError(f"output path is a symbolic link: {raw}")
            if not raw.is_file() and not raw.is_dir():
                raise OutputPathError(f"output path has unsupported file type: {raw}")
            if raw.is_file() and raw.stat().st_nlink > 1:
                raise OutputPathError(f"output path is a hard link: {raw}")
        real = _canonical(raw)
        if not _within(real, self.root):
            raise OutputPathError(f"output path escapes output directory: {raw}")
        if _within(real, self.repo_root):
            raise OutputPathError(f"output path resolves inside repository: {raw}")
        return raw

    def _check_component(self, path: Path, *, require_dir: bool) -> None:
        _check_existing_node(path, self.root, self.repo_root)
        if require_dir and path.exists() and not path.is_dir():
            raise OutputPathError(f"output path is not a directory: {path}")

    def ensure_dir(self, target: PathLike) -> Path:
        raw = self._check_target(target)
        if not self.root.exists():
            try:
                self.root.mkdir(parents=True, exist_ok=True)
            except OSError as error:
                raise OutputPathError(f"cannot create output directory {self.root}: {error}") from error
            self._check_component(self.root, require_dir=True)
        relative = raw.relative_to(self.root)
        current = self.root
        for part in relative.parts:
            current = current / part
            if current.is_symlink():
                raise OutputPathError(f"output path component is a symbolic link: {current}")
            if not current.exists():
                try:
                    current.mkdir()
                except FileExistsError:
                    pass
                except OSError as error:
                    raise OutputPathError(f"cannot create output directory {current}: {error}") from error
            self._check_component(current, require_dir=True)
        return raw

    def ensure_file(self, target: PathLike) -> Path:
        raw = self._check_target(target)
        parent = raw.parent
        self.ensure_dir(parent)
        raw = self._check_target(target)
        if raw.exists() and not raw.is_file():
            raise OutputPathError(f"output path is not a regular file: {raw}")
        return raw

    def require_file(self, target: PathLike) -> Path:
        raw = self._check_target(target, must_exist=True)
        if not raw.exists() or not raw.is_file():
            raise OutputPathError(f"output file is missing or not a regular file: {raw}")
        return raw

    def write_bytes(self, target: PathLike, data: bytes) -> Path:
        raw = self.ensure_file(target)
        flags = os.O_WRONLY | os.O_CREAT | os.O_TRUNC
        if hasattr(os, "O_NOFOLLOW"):
            flags |= os.O_NOFOLLOW
        try:
            descriptor = os.open(raw, flags, 0o644)
        except OSError as error:
            raise OutputPathError(f"cannot open output file {raw}: {error}") from error
        try:
            with os.fdopen(descriptor, "wb") as handle:
                handle.write(data)
        except OSError as error:
            raise OutputPathError(f"cannot write output file {raw}: {error}") from error
        return raw

    def write_bytes_atomic(self, target: PathLike, data: bytes) -> Path:
        raw = self.ensure_file(target)
        parent = raw.parent
        descriptor = -1
        temp_path: Path | None = None
        try:
            descriptor, temp_name = tempfile.mkstemp(
                prefix=f".{raw.name}.tmp-", dir=str(parent)
            )
            temp_path = Path(temp_name)
            self._check_target(temp_path)
            try:
                os.fchmod(descriptor, 0o644)
            except OSError:
                pass
            with os.fdopen(descriptor, "wb") as handle:
                descriptor = -1
                handle.write(data)
                handle.flush()
                os.fsync(handle.fileno())
            self._check_target(raw)
            os.replace(temp_path, raw)
            temp_path = None
            return raw
        except OSError as error:
            raise OutputPathError(f"cannot atomically write output file {raw}: {error}") from error
        finally:
            if descriptor >= 0:
                try:
                    os.close(descriptor)
                except OSError:
                    pass
            if temp_path is not None:
                try:
                    os.unlink(temp_path)
                except OSError:
                    pass

    def write_text(
        self,
        target: PathLike,
        text: str,
        *,
        encoding: str = "ascii",
        errors: str = "strict",
    ) -> Path:
        return self.write_bytes(target, text.encode(encoding, errors=errors))

    def write_text_atomic(
        self,
        target: PathLike,
        text: str,
        *,
        encoding: str = "ascii",
        errors: str = "strict",
    ) -> Path:
        return self.write_bytes_atomic(target, text.encode(encoding, errors=errors))

    def read_bytes(self, target: PathLike) -> bytes:
        raw = self.require_file(target)
        try:
            return raw.read_bytes()
        except OSError as error:
            raise OutputPathError(f"cannot read output file {raw}: {error}") from error

    def read_text(
        self,
        target: PathLike,
        *,
        encoding: str = "ascii",
        errors: str = "strict",
    ) -> str:
        return self.read_bytes(target).decode(encoding, errors=errors)
