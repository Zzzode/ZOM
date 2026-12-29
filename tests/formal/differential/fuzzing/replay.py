"""Deterministic counterexample regression replay for Stage 2c differential fuzzing."""

from __future__ import annotations

import time
from pathlib import Path
from typing import Any

import pathsafe


def replay_command(
    runner: Any, script_dir: Path, repo_root: Path, args: list[str]
) -> int:
    log = runner.log
    usage = runner.usage
    verify_manifest = runner.verify_manifest
    check_tools_for_run = runner.check_tools_for_run
    load_regressions = runner.load_regressions
    load_mutations = runner.load_mutations
    _select_units = runner._select_units
    load_bundle = runner.load_bundle
    load_catalog = runner.load_catalog
    execute_unit = runner.execute_unit
    apply_mutation_record = runner.apply_mutation_record
    _write_receipt = runner._write_receipt
    sha256_file = runner.sha256_file
    _tool_identity = runner._tool_identity
    _repository_identity = runner._repository_identity
    if args:
        log(f"formal-differential-fuzzing: unknown replay option: {args[0]}", error=True)
        usage()
        return 2
    if verify_manifest(script_dir, repo_root) != 0:
        return 2
    tools, tool_rc = check_tools_for_run(repo_root)
    if tool_rc != 0 or tools is None:
        return 2
    output_dir = tools["output_dir"]
    safe_output = tools["safe_output"]
    bundle = load_bundle(repo_root)
    try:
        safe_output.ensure_dir(output_dir / "logs")
    except pathsafe.OutputPathError as error:
        log(f"formal-differential-fuzzing: {error}", error=True)
        return 2
    regressions = load_regressions(script_dir)
    mutation_specs = load_mutations(script_dir)
    units, unit_errors = _select_units(
        "tier0", None, bundle, load_catalog(script_dir), regressions, script_dir
    )
    if unit_errors:
        for error in unit_errors:
            log(f"formal-differential-fuzzing: {error}", error=True)
        return 2
    regression_units = [unit for unit in units if unit["kind"] == "regression"]
    if len(regression_units) != len(regressions):
        log("formal-differential-fuzzing: regression unit selection mismatch", error=True)
        return 2
    replay_started = time.time()
    deadline = time.monotonic() + float(bundle["bounds"]["wall_budget_tier0_seconds"])
    mutation_records: list[dict[str, Any]] = []
    unit_records: list[dict[str, Any]] = []
    overall_failed = False
    for unit in regression_units:
        record = execute_unit(unit, tools, repo_root, deadline, bundle)
        unit_records.append(record)
        if record["status"] != "passed":
            overall_failed = True
        metadata = unit["metadata"]
        mutation_id = metadata.get("mutation")
        if mutation_id is not None:
            spec = mutation_specs.get(mutation_id)
            if spec is None:
                mutation_records.append(
                    {
                        "id": mutation_id,
                        "status": "error",
                        "reason": "unknown regression mutation",
                    }
                )
                overall_failed = True
                continue
            mutation_record = apply_mutation_record(record, spec, tools, deadline)
            mutation_records.append(mutation_record)
            if mutation_record["status"] != "killed":
                overall_failed = True
            expected_signature = metadata.get("signature")
            if (
                expected_signature is not None
                and mutation_record.get("signature") != expected_signature
            ):
                mutation_record["status"] = "error"
                mutation_record["reason"] = "regression mutation signature mismatch"
                overall_failed = True
    if time.monotonic() >= deadline:
        overall_failed = True
        log("formal-differential-fuzzing: replay global wall budget exhausted", error=True)
    receipt = {
        "contract": "zom-assurance-replay",
        "status": "failed" if overall_failed else "passed",
        "layer": "Layer 3b",
        "stage": "Stage 2c",
        "duration_seconds": round(time.time() - replay_started, 3),
        "manifest_sha256": sha256_file(repo_root / "tests" / "formal" / "assurance-manifest.json"),
        "tools": _tool_identity(
            tools,
            repo_root,
            sha256_file(repo_root / "tests" / "formal" / "assurance-manifest.json"),
        ),
        "repository": _repository_identity(repo_root),
        "summary": {
            "regressions": len(unit_records),
            "passed": sum(1 for record in unit_records if record["status"] == "passed"),
            "failed": sum(1 for record in unit_records if record["status"] != "passed"),
            "mutations_killed": sum(1 for record in mutation_records if record["status"] == "killed"),
            "mutations_failed": sum(1 for record in mutation_records if record["status"] != "killed"),
        },
        "units": unit_records,
        "mutations": mutation_records,
    }
    receipt_path = _write_receipt(safe_output, receipt, "assurance-replay.json")
    print(f"receipt: {receipt_path}")
    if overall_failed:
        log("formal-differential-fuzzing: replay FAILED", error=True)
        return 1
    print(
        f"formal-differential-fuzzing: replay passed "
        f"(regressions={len(unit_records)}, mutations_killed={receipt['summary']['mutations_killed']})"
    )
    return 0
