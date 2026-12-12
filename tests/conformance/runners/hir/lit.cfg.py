"""Run FileCheck artifact expectations against the conformance fixtures."""

import os
from pathlib import Path
import shlex
import sys

import lit.formats
import lit.util

config.name = "ZOM-HIR-Conformance"
config.test_format = lit.formats.ShTest()
config.suffixes = [".check"]
config.excludes = ["README.md", "lit.cfg.py"]

conformance_root = Path(__file__).resolve().parents[2]
repo_root = conformance_root.parents[1]
configured_build = os.environ.get("CMAKE_BINARY_DIR")
if configured_build:
    build_root = Path(configured_build)
    zomc_path = build_root / "bin" / "zomc"
else:
    build_names = ("build-sanitizer", "build", "build-debug", "build-release")
    candidates = (repo_root / name / "bin" / "zomc" for name in build_names)
    zomc_path = next((path for path in candidates if path.is_file()), None)
    if zomc_path is None:
        zomc_path = lit.util.which("zomc")
    build_root = repo_root / "build-sanitizer"

if zomc_path is None or not Path(zomc_path).is_file():
    lit_config.fatal("Could not find zomc compiler for HIR conformance")

config.test_source_root = str(conformance_root / "expectations" / "hir")
exec_root = build_root / "lit-exec" / "hir"
exec_root.mkdir(parents=True, exist_ok=True)
config.test_exec_root = str(exec_root)
config.environment["TMPDIR"] = str(exec_root)

package_runner = repo_root / "tests" / "tools" / "run-zomc-package.py"
filecheck = repo_root / "tests" / "tools" / "filecheck.py"
config.substitutions.extend(
    [
        ("%zomc", shlex.join([sys.executable, str(package_runner), "--zomc", str(zomc_path)])),
        ("%corpus", shlex.quote(str(conformance_root / "corpus"))),
        ("%repo", shlex.quote(str(repo_root))),
        ("%FileCheck", shlex.join([sys.executable, str(filecheck)])),
    ]
)

if os.environ.get("ZOM_ENABLE_COVERAGE"):
    coverage_dir = build_root / "coverage"
    coverage_dir.mkdir(parents=True, exist_ok=True)
    config.environment["LLVM_PROFILE_FILE"] = str(coverage_dir / "hir-lit-%4m.profraw")
    config.environment["ZC_CLEAN_SHUTDOWN"] = "1"
