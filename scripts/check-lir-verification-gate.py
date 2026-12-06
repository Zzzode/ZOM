#!/usr/bin/env python3
"""Inventory the structural verification and incident path before LLVM emission.

The object-emission CLI test exercises the shared failure path and checks the
process status, incident rendering, and absence of an emitted artifact.
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CLI_DIR = Path("tools/zomc")
EMITTER_BODY = re.compile(
    r"^CompilerMain::NativeObjectResult CompilerMain::buildNativeObject\(\) \{\n"
    r"(?P<body>.*?)^\}",
    re.MULTILINE | re.DOTALL,
)
TRANSLATION_CALL = re.compile(r"\.\s*translate\s*\(\s*lirModule\b")

REQUIRED_MARKERS = (
    "backend::llvm::LlvmTranslator translator;",
    "lir::LirStructuralVerifier::verify(lirModule)",
    "if (structural != zc::none)",
    "lir::projectLirVerificationIncident(ZC_ASSERT_NONNULL(structural))",
    "commandIncidents.merge(",
    "return NativeObjectResult(ReportedLirIncident{});",
    "translator.translate(lirModule, ZC_ASSERT_NONNULL(verifiedTarget), level)",
)


def load_sources() -> dict[Path, str]:
    return {
        path.relative_to(ROOT): path.read_text(encoding="utf-8")
        for path in sorted((ROOT / CLI_DIR).iterdir())
        if path.is_file() and path.suffix in {".cc", ".h"}
    }


def check_sources(files: dict[Path, str]) -> list[str]:
    emitters = [(path, body) for path, text in files.items() for body in EMITTER_BODY.finditer(text)]
    if len(emitters) != 1:
        return [f"{CLI_DIR}: expected one production LLVM emission body, found {len(emitters)}"]
    owner, emitter = emitters[0]
    body = emitter.group("body")
    failures = [f"{owner}: missing {marker}" for marker in REQUIRED_MARKERS if marker not in body]
    if not failures:
        positions = [body.index(marker) for marker in REQUIRED_MARKERS]
        if positions != sorted(positions):
            failures.append(
                f"{owner}: structural verification and incident projection must precede LLVM"
            )
    for path, text in files.items():
        if path == owner:
            text = text[: emitter.start()] + text[emitter.end() :]
        if TRANSLATION_CALL.search(text):
            failures.append(f"{path}: LIR translation bypasses the production emission body")
    if len(TRANSLATION_CALL.findall(body)) != 1:
        failures.append(f"{owner}: expected one LIR translation in the production emission body")
    return failures


def run_self_test() -> list[str]:
    production = load_sources()
    failures = check_sources(production)
    if failures:
        return failures
    owner = next(path for path, text in production.items() if EMITTER_BODY.search(text))
    emitter = production[owner]
    for marker in REQUIRED_MARKERS:
        if not check_sources({**production, owner: emitter.replace(marker, "", 1)}):
            failures.append(f"failed to detect missing production stage: {marker}")
    translate = REQUIRED_MARKERS[-1]
    verifier = REQUIRED_MARKERS[1]
    moved = emitter.replace(translate, "", 1).replace(verifier, translate + "\n" + verifier, 1)
    if not check_sources({**production, owner: moved}):
        failures.append("failed to detect early LLVM translation")

    other = CLI_DIR / "injected-emitter.h"
    detached_verifier = dict(production)
    detached_verifier[owner] = emitter.replace(verifier, "", 1)
    detached_verifier[other] = f"void checkStructure() {{ {verifier}; }}\n"
    if not check_sources(detached_verifier):
        failures.append("accepted a verifier in a different file from LLVM emission")

    bypass = {**production, other: f"void skipVerification() {{ {translate}; }}\n"}
    if not any("bypasses the production emission body" in error for error in check_sources(bypass)):
        failures.append("failed to detect unverified LLVM translation in a split header")

    relocated = dict(production)
    relocated[CLI_DIR / "relocated-emitter.cc"] = relocated.pop(owner)
    if check_sources(relocated):
        failures.append("failed to recognize the verified emitter after relocation")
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

    failures = check_sources(load_sources())
    if failures:
        for failure in failures:
            print(f"LIR verification gate failed:\n  - {failure}", file=sys.stderr)
        return 1
    print("LIR verification production-stage gate passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
