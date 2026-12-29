#!/usr/bin/env bash
# Layer 3b Stage 2b MIR differential oracle runner for RFC 0071 Track A.
#
# Subcommands:
#   list
#   verify-manifest
#   self-test
#   run --tier tier0|tier1 [--harness ID] [--mutation]
#
# Exit codes: 0 success, 1 semantic mismatch, survived mutation, insufficient
# coverage, unknown unsupported construct, timeout, or bound exhaustion,
# 2 usage, manifest invalid, or missing tool or runtime asset.

set -u
set -o pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../../.." && pwd)"

if ! command -v python3 >/dev/null 2>&1; then
  echo "formal-differential: python3 is required" >&2
  exit 2
fi

export PYTHONDONTWRITEBYTECODE=1
exec python3 "$SCRIPT_DIR/interpreter/oracle.py" "$SCRIPT_DIR" "$REPO_ROOT" "$@"
