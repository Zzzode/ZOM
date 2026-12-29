#!/usr/bin/env bash
# Stage 2c type-and-ownership directed differential fuzzing runner for RFC 0071.
#
# Subcommands:
#   list
#   verify-manifest
#   run --tier tier0|tier1 [--seed-count N] [--wall-budget-seconds S]
#       [--workers W] [--mutation]
#   replay
#   minimize --seed S --mutation ID
#   alive2-check --tier tier0|tier1
#
# Exit codes: 0 success, 1 fuzzing, mutation, minimization, Alive2, budget,
# coverage, or three-way oracle failure, 2 usage, manifest, or tool error.

set -u
set -o pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../../../.." && pwd)"

if ! command -v python3 >/dev/null 2>&1; then
  echo "formal-differential-fuzzing: python3 is required" >&2
  exit 2
fi

export PYTHONDONTWRITEBYTECODE=1
exec python3 "$SCRIPT_DIR/runner.py" "$SCRIPT_DIR" "$REPO_ROOT" "$@"
