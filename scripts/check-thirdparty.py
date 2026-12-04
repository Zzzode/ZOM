#!/usr/bin/env python3
# Copyright (c) 2026 Zode.Z. All rights reserved
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

"""Verify the pinned source inventories of the libraries built under thirdparty."""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import stat
import sys
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
THIRD_PARTY_ROOT = ROOT / "thirdparty"
MANIFEST_PATH = THIRD_PARTY_ROOT / "third-party-manifest.json"
EMPTY_SHA256 = hashlib.sha256(b"").hexdigest()
FORBIDDEN_CMAKE_DEPENDENCY_DISCOVERY = (
    "find_package",
    "find_library",
    "find_path",
    "find_file",
    "pkg_check_modules",
)

DEPENDENCIES = {
    "libarchive": {
        "version": "v3.8.8",
        "commit": "7219b0134d771dc4b51bf86b4d01761b87398b1b",
        "archive_url": "https://github.com/libarchive/libarchive/archive/refs/tags/v3.8.8.tar.gz",
        "archive_sha256": "528f9c91e11238cbb5ce6d79b20fa3bb48a5cd124008036af1913d84fc5ba420",
        "spdx": "BSD-2-Clause",
        "license": "LICENSE",
        "compile_options": [
            "C11",
            "static",
            "posix-ustar-only",
            "external-zstd-stream",
            "no-filter-autodiscovery",
        ],
    },
    "libsodium": {
        "version": "1.0.22-RELEASE",
        "commit": "77e1ce5d6dee871c49ef211222ba18ef0c486bda",
        "archive_url": "https://github.com/jedisct1/libsodium/archive/refs/tags/1.0.22-RELEASE.tar.gz",
        "archive_sha256": "5838bb0c3da6148c24ebe531d1ed1297de9a87aea77d426bcd99f289e681631c",
        "spdx": "ISC",
        "license": "LICENSE",
        "compile_options": [
            "C11",
            "static",
            "minimal-link-closure",
            "no-assembly",
            "CONFIGURED=1",
            "MINIMAL=1",
            "SODIUM_LIBRARY_MINIMAL=1",
            "SODIUM_STATIC=1",
            "HAVE_POSIX_MEMALIGN=1:on-UNIX",
            "HAVE_PTHREAD=1:on-UNIX",
            "HAVE_SYSCONF=1:on-UNIX",
            "HAVE_TI_MODE=1:on-Clang-or-GNU",
            "-Wno-unknown-pragmas:on-Clang-or-GNU:upstream-policy",
            "-Wno-unused-function:on-Clang-or-GNU:upstream-policy",
        ],
    },
    "tomlplusplus": {
        "version": "v3.4.0",
        "commit": "30172438cee64926dc41fdd9c11fb3ba5b2ba9de",
        "archive_url": "https://github.com/marzer/tomlplusplus/archive/refs/tags/v3.4.0.tar.gz",
        "archive_sha256": "8517f65938a4faae9ccf8ebb36631a38c1cadfb5efa85d9a72e15b9e97d25155",
        "spdx": "MIT",
        "license": "LICENSE",
        "compile_options": ["header-only", "TOML_EXCEPTIONS=0"],
    },
    "yyjson": {
        "version": "0.9.0",
        "archive_url": "https://github.com/ibireme/yyjson/archive/refs/tags/0.9.0.tar.gz",
        "archive_sha256": "59902bea55585d870fd7681eabe6091fbfd1a8776d1950f859d2dbbd510c74bd",
        "spdx": "MIT",
        "license": "LICENSE",
        "compile_options": ["C11", "static"],
    },
    "zstd": {
        "version": "v1.5.7",
        "commit": "f8745da6ff1ad1e7bab384bd1f9d742439278e99",
        "archive_url": "https://github.com/facebook/zstd/archive/refs/tags/v1.5.7.tar.gz",
        "archive_sha256": "37d7284556b20954e56e1ca85b80226768902e2edabd3b649e9e72c0c9012ee3",
        "spdx": "BSD-3-Clause",
        "license": "LICENSE",
        "compile_options": [
            "C11",
            "static",
            "decompression-only",
            "ZSTD_DISABLE_ASM=1",
            "ZSTD_LEGACY_SUPPORT=0",
            "ZSTD_MULTITHREAD=0",
        ],
    },
}


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def encode_u32(value: int) -> bytes:
    return value.to_bytes(4, byteorder="big", signed=False)


def encode_u64(value: int) -> bytes:
    return value.to_bytes(8, byteorder="big", signed=False)


def inventory(dependency: str) -> tuple[list[dict[str, object]], str]:
    root = THIRD_PARTY_ROOT / dependency
    if root.is_symlink() or not root.is_dir():
        raise ValueError(f"missing vendored dependency directory: {root.relative_to(ROOT)}")

    records: list[dict[str, object]] = []
    digest = hashlib.sha256()
    for path in sorted(root.rglob("*")):
        mode = path.lstat().st_mode
        if stat.S_ISLNK(mode) or not (stat.S_ISREG(mode) or stat.S_ISDIR(mode)):
            raise ValueError(f"non-regular vendored entry: {path.relative_to(ROOT)}")
        if not path.is_file():
            continue
        relative = path.relative_to(root).as_posix()
        if relative == "CMakeLists.txt":
            continue
        data = path.read_bytes()
        path_bytes = relative.encode("utf-8")
        digest.update(encode_u32(len(path_bytes)))
        digest.update(path_bytes)
        digest.update(encode_u64(len(data)))
        digest.update(data)
        records.append({"path": relative, "size": len(data), "sha256": sha256(data)})
    return records, digest.hexdigest()


def enabled_sources(dependency: str, files: list[dict[str, object]]) -> list[str]:
    path = THIRD_PARTY_ROOT / dependency / "CMakeLists.txt"
    cmake = path.read_text(encoding="utf-8")
    validate_cmake_policy(path, cmake)
    source_list = re.search(r"set\(vendor_sources\s+([^)]*)\)", cmake)
    sources = source_list[1].split() if source_list else []
    retained = {
        str(record["path"])
        for record in files
        if str(record["path"]).endswith((".c", ".cc", ".cpp", ".S"))
    }
    if set(sources) != retained or len(sources) != len(retained):
        raise ValueError(f"{path.relative_to(ROOT)}: vendor_sources differs from retained sources")
    return sorted(sources)


def generated_manifest() -> dict[str, object]:
    dependencies: dict[str, object] = {}
    for name, metadata in sorted(DEPENDENCIES.items()):
        files, content_digest = inventory(name)
        license_path = THIRD_PARTY_ROOT / name / str(metadata["license"])
        if not license_path.is_file():
            raise ValueError(f"missing vendored license: {license_path.relative_to(ROOT)}")
        compiled_sources = enabled_sources(name, files)
        enabled_headers = [
            record["path"]
            for record in files
            if str(record["path"]).endswith((".h", ".hh", ".hpp", ".inl"))
        ]
        dependencies[name] = {
            **metadata,
            "local_patch_sha256": EMPTY_SHA256,
            "extracted_content_sha256": content_digest,
            "enabled_sources": compiled_sources,
            "enabled_headers": enabled_headers,
            "files": files,
        }
    return {"dependencies": dependencies}


def canonical_json(value: dict[str, object]) -> str:
    return json.dumps(value, indent=2, sort_keys=True, ensure_ascii=True) + "\n"


def validate_cmake_policy(path: Path, cmake: str) -> None:
    for forbidden in FORBIDDEN_CMAKE_DEPENDENCY_DISCOVERY:
        if re.search(rf"\b{forbidden}\s*\(", cmake, re.IGNORECASE):
            raise ValueError(
                f"{path.relative_to(ROOT)}: forbidden system dependency discovery: {forbidden}"
            )


def expected_manifest_text() -> str:
    top_level_cmake = THIRD_PARTY_ROOT / "CMakeLists.txt"
    validate_cmake_policy(top_level_cmake, top_level_cmake.read_text(encoding="utf-8"))
    return canonical_json(generated_manifest())


def check() -> int:
    if not MANIFEST_PATH.is_file():
        print(f"error: missing {MANIFEST_PATH.relative_to(ROOT)}", file=sys.stderr)
        return 1
    try:
        actual = MANIFEST_PATH.read_text(encoding="utf-8")
        expected = expected_manifest_text()
    except (OSError, ValueError) as error:
        print(f"error: {error}", file=sys.stderr)
        return 1
    if actual != expected:
        print(
            "error: vendored dependency inventory drift; run "
            "scripts/check-thirdparty.py --write",
            file=sys.stderr,
        )
        return 1
    print("vendored dependency inventory check passed")
    return 0


def self_test() -> int:
    try:
        pristine_text = MANIFEST_PATH.read_text(encoding="utf-8")
        pristine = json.loads(pristine_text)
        expected = expected_manifest_text()
    except (OSError, ValueError, json.JSONDecodeError) as error:
        print(f"error: cannot prepare vendored checker self-test: {error}", file=sys.stderr)
        return 1

    if pristine_text != expected:
        print("error: pristine vendored manifest fails before mutation", file=sys.stderr)
        return 1

    dependency_name = sorted(pristine["dependencies"])[0]

    def mutated_manifest(mutator) -> str:
        candidate = json.loads(pristine_text)
        mutator(candidate["dependencies"][dependency_name])
        return canonical_json(candidate)

    mutations = {
        "archive URL": lambda dependency: dependency.__setitem__(
            "archive_url", "https://invalid.example/source.tar.gz"
        ),
        "tag": lambda dependency: dependency.__setitem__("version", "v0.0.0"),
        "commit": lambda dependency: dependency.__setitem__("commit", "0" * 40),
        "SPDX identifier": lambda dependency: dependency.__setitem__(
            "spdx", "LicenseRef-Invalid"
        ),
        "archive digest": lambda dependency: dependency.__setitem__(
            "archive_sha256", "0" * 64
        ),
        "extracted digest": lambda dependency: dependency.__setitem__(
            "extracted_content_sha256", "0" * 64
        ),
        "compile options": lambda dependency: dependency["compile_options"].append(
            "system-fallback"
        ),
        "patch digest": lambda dependency: dependency.__setitem__(
            "local_patch_sha256", "0" * 64
        ),
        "removed declared file": lambda dependency: dependency["files"].pop(),
        "added undeclared file": lambda dependency: dependency["files"].append(
            {"path": "injected.c", "size": 0, "sha256": EMPTY_SHA256}
        ),
        "enabled source inventory": lambda dependency: dependency[
            "enabled_sources"
        ].append("injected.c"),
    }
    for name, mutator in mutations.items():
        if mutated_manifest(mutator) == expected:
            print(f"error: checker accepted {name} mutation", file=sys.stderr)
            return 1

    cmake_path = THIRD_PARTY_ROOT / dependency_name / "CMakeLists.txt"
    pristine_cmake = cmake_path.read_text(encoding="utf-8")
    for name, injection in (
        ("find_package", "\nfind_package(OpenSSL REQUIRED)\n"),
        ("find_library", "\nfind_library (HOST_CRYPTO crypto REQUIRED)\n"),
        ("pkg-config fallback", "\npkg_check_modules(HOST_ZSTD libzstd)\n"),
    ):
        try:
            validate_cmake_policy(cmake_path, pristine_cmake + injection)
        except ValueError:
            continue
        print(f"error: checker accepted {name} injection", file=sys.stderr)
        return 1

    print("vendored dependency checker self-test passed")
    return 0


def write() -> int:
    try:
        manifest = expected_manifest_text()
        MANIFEST_PATH.write_text(manifest, encoding="utf-8", newline="\n")
    except (OSError, ValueError) as error:
        print(f"error: {error}", file=sys.stderr)
        return 1
    print(f"wrote {MANIFEST_PATH.relative_to(ROOT)}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="Verify pinned third-party source inventories")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--check", action="store_true", help="verify the checked inventory")
    mode.add_argument("--write", action="store_true", help="regenerate the checked inventory")
    mode.add_argument(
        "--self-test", action="store_true", help="prove required mutations are rejected"
    )
    args = parser.parse_args()
    if args.write:
        return write()
    if args.self_test:
        return self_test()
    return check()


if __name__ == "__main__":
    raise SystemExit(main())
