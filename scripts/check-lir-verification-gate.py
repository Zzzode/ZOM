#!/usr/bin/env python3
"""Inventory the structural verification and incident path before LLVM emission.

The object-emission CLI test exercises the shared failure path and checks the
process status, incident rendering, and absence of an emitted artifact.
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ZOMC = ROOT / "utils" / "zomc" / "zomc.cc"

REQUIRED_MARKERS = (
    "lir::LirStructuralVerifier::verify(lirModule)",
    "if (structural != zc::none)",
    "lir::projectLirVerificationIncident(ZC_ASSERT_NONNULL(structural))",
    "commandIncidents.merge(",
    "return NativeObjectResult(ReportedLirIncident{});",
    "translator.translate(lirModule, ZC_ASSERT_NONNULL(verifiedTarget), level)",
)


def missing_in(text: str) -> list[str]:
    start = text.find("backend::llvm::LlvmTranslator translator;")
    if start < 0:
        return ["missing production LLVM emission path"]
    path = text[start:]
    failures = [marker for marker in REQUIRED_MARKERS if marker not in path]
    if not failures:
        positions = [path.index(marker) for marker in REQUIRED_MARKERS]
        if positions != sorted(positions):
            failures.append("structural verification and incident projection must precede LLVM")
    return failures


def run_check() -> list[str]:
    if not ZOMC.is_file():
        return [f"missing production emitter source: {ZOMC}"]
    return missing_in(ZOMC.read_text(encoding="utf-8"))


def run_self_test() -> list[str]:
    production = ZOMC.read_text(encoding="utf-8")
    failures = run_check()
    for marker in REQUIRED_MARKERS:
        if not missing_in(production.replace(marker, "", 1)):
            failures.append(f"failed to detect missing production stage: {marker}")
    translate = REQUIRED_MARKERS[-1]
    moved = production.replace(translate, "", 1).replace(
        REQUIRED_MARKERS[0], translate + "\n" + REQUIRED_MARKERS[0], 1
    )
    if not missing_in(moved):
        failures.append("failed to detect early LLVM translation")
    return failures


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args()
    if not args.check and not args.self_test:
        parser.error("one of --check or --self-test is required")

    if args.self_test:
        failures = run_self_test()
        if failures:
            for failure in failures:
                print(failure, file=sys.stderr)
            return 1
        print("self-test passed")
        return 0

    failures = run_check()
    if failures:
        for failure in failures:
            print(f"LIR verification gate failed:\n  - {failure}", file=sys.stderr)
        return 1
    print("LIR verification production-stage gate passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
