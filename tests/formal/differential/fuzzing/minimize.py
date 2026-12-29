"""Counterexample minimization and isolated mutation helpers for Stage 2c."""

from __future__ import annotations

import copy
import hashlib
import sys
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Callable, Optional

_FUZZ_DIR = Path(__file__).resolve().parent
_DIFF_DIR = _FUZZ_DIR.parent
for _path in (str(_DIFF_DIR), str(_FUZZ_DIR)):
    if _path not in sys.path:
        sys.path.insert(0, _path)

from interpreter import built_mir, machine, oracle  # noqa: E402
from render import render_program  # noqa: E402
from typed_model import (  # noqa: E402
    ArrayLit,
    Assign,
    Binary,
    Block,
    Borrow,
    Call,
    Deref,
    EnumLit,
    ErrorLit,
    Expr,
    Field,
    ForceUnwrap,
    Function,
    If,
    Index,
    Let,
    MatchExpr,
    Program,
    Propagate,
    Return,
    Stmt,
    StructLit,
    TupleIndex,
    TupleLit,
    Unary,
    Var,
    While,
    collect_var_reads,
)

META_HOOKS = ("mul-as-add", "comparison-invert")
COMPARISON_FLIP = {
    "eq": "ne",
    "ne": "eq",
    "lt": "ge",
    "ge": "lt",
    "le": "gt",
    "gt": "le",
}


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


class MutationError(ValueError):
    """Raised when a mutation specification cannot be applied."""


class MinimizeError(ValueError):
    """Raised when minimization cannot preserve the requested signature."""


def _operand_is_bool(rvalue, module) -> bool:
    for operand in (rvalue.left, rvalue.right):
        if operand is None:
            continue
        type_info = None
        if operand.kind == "const":
            type_info = operand.constant_type
        elif operand.place is not None:
            type_info = operand.place.result_type
        if (
            type_info is not None
            and type_info.kind == "primitive"
            and type_info.primitive == "bool"
        ):
            return True
    return False


def apply_isolated_meta_mutation(module: built_mir.Module, hook: str):
    """Apply an isolated interpreter meta mutation to a copied decoded module."""

    if hook not in META_HOOKS:
        raise MutationError(f"unknown isolated interpreter meta mutation: {hook}")
    mutated = copy.deepcopy(module)
    changed = 0
    for function in mutated.functions:
        for block in function.blocks:
            for statement in block.statements:
                rvalue = statement.rvalue
                if rvalue is None:
                    continue
                if hook == "mul-as-add":
                    if rvalue.kind == "arithmetic" and rvalue.op == "mul":
                        rvalue.op = "add"
                        changed += 1
                elif hook == "comparison-invert":
                    if (
                        rvalue.kind == "comparison"
                        and rvalue.op in COMPARISON_FLIP
                        and not _operand_is_bool(rvalue, mutated)
                    ):
                        rvalue.op = COMPARISON_FLIP[rvalue.op]
                        changed += 1
    return mutated, changed


def apply_mir_mutation(module: built_mir.Module, selector: dict, replacement: dict):
    try:
        patched_dump, changed, description = oracle.apply_mir_mutation(
            module, selector, replacement
        )
    except oracle.MutationError as error:
        raise MutationError(str(error)) from error
    if not changed:
        return None, None, False, description
    try:
        mutated = built_mir.decode_dump(patched_dump)
    except built_mir.DecodeError as error:
        raise MutationError(f"independent decoder rejected mutated MIR: {error}") from error
    return mutated, patched_dump, True, description


def outcome_mode(outcome) -> str:
    if outcome.exit_code == 101 or outcome.stderr:
        return "panic"
    return "normal"


def outcome_signature(baseline, mutant) -> dict[str, Any]:
    diff_fields = []
    for name in ("exited", "exit_code", "signal", "stdout", "stderr"):
        if getattr(baseline, name) != getattr(mutant, name):
            diff_fields.append(name)
    return {
        "baseline_mode": outcome_mode(baseline),
        "mutant_mode": outcome_mode(mutant),
        "diff_fields": diff_fields,
    }


def divergence_category(signature: dict[str, Any]) -> str:
    fields = ",".join(signature.get("diff_fields", [])) or "none"
    return (
        f"{signature.get('baseline_mode', 'unknown')}->"
        f"{signature.get('mutant_mode', 'unknown')}:{fields}"
    )


def run_machine(module, source_bytes: bytes, bounds: machine.Bounds):
    reference = machine.Machine(module, source_bytes, bounds)
    outcome, events = reference.run()
    return outcome, events


def _collect_calls(expr: Expr) -> set[str]:
    names: set[str] = set()
    if isinstance(expr, Call):
        names.add(expr.name)
        for argument in expr.args:
            names.update(_collect_calls(argument))
    elif isinstance(expr, Binary):
        names.update(_collect_calls(expr.left))
        names.update(_collect_calls(expr.right))
    elif isinstance(expr, Unary):
        names.update(_collect_calls(expr.operand))
    elif isinstance(expr, (Field, TupleIndex)):
        names.update(_collect_calls(expr.base))
    elif isinstance(expr, Index):
        names.update(_collect_calls(expr.base))
        names.update(_collect_calls(expr.index))
    elif isinstance(expr, Borrow):
        names.update(_collect_calls(expr.place))
    elif isinstance(expr, Deref):
        names.update(_collect_calls(expr.place))
    elif isinstance(expr, StructLit):
        for _, value in expr.fields:
            names.update(_collect_calls(value))
    elif isinstance(expr, (TupleLit, ArrayLit)):
        for item in expr.items:
            names.update(_collect_calls(item))
    elif isinstance(expr, EnumLit):
        for item in expr.args:
            names.update(_collect_calls(item))
    elif isinstance(expr, ErrorLit):
        for _, value in expr.fields:
            names.update(_collect_calls(value))
    elif isinstance(expr, (Propagate, ForceUnwrap)):
        names.update(_collect_calls(expr.operand))
    elif isinstance(expr, MatchExpr):
        names.update(_collect_calls(expr.scrutinee))
        for arm in expr.arms:
            names.update(_collect_calls(arm.value))
    return names


def _collect_stmt_calls(statement: Stmt) -> set[str]:
    names: set[str] = set()
    if isinstance(statement, Let):
        names.update(_collect_calls(statement.value))
    elif isinstance(statement, Assign):
        names.update(_collect_calls(statement.target))
        names.update(_collect_calls(statement.value))
    elif isinstance(statement, Return):
        names.update(_collect_calls(statement.value))
    elif isinstance(statement, If):
        names.update(_collect_calls(statement.condition))
        for child in statement.then_body:
            names.update(_collect_stmt_calls(child))
        for child in statement.else_body:
            names.update(_collect_stmt_calls(child))
    elif isinstance(statement, While):
        names.update(_collect_calls(statement.condition))
        for child in statement.body:
            names.update(_collect_stmt_calls(child))
    elif isinstance(statement, Block):
        for child in statement.body:
            names.update(_collect_stmt_calls(child))
    return names


def _called_functions(program: Program) -> set[str]:
    names: set[str] = set()
    for function in program.functions:
        for statement in function.body:
            names.update(_collect_stmt_calls(statement))
    return names


def _decl_referenced(program: Program, name: str) -> bool:
    text = render_program(program)
    return len(text.split(name)) > 2


def _get_path(body: list[Stmt], steps: list[tuple[int, Optional[str]]]) -> Stmt:
    index, branch = steps[0]
    statement = body[index]
    if len(steps) == 1:
        return statement
    if isinstance(statement, If):
        child = statement.then_body if branch == "then" else statement.else_body
    elif isinstance(statement, While):
        child = statement.body
    elif isinstance(statement, Block):
        child = statement.body
    else:
        raise MinimizeError("statement path does not descend into a block")
    return _get_path(child, steps[1:])


def _delete_path(body: list[Stmt], steps: list[tuple[int, Optional[str]]]) -> None:
    index, branch = steps[0]
    if len(steps) == 1:
        body.pop(index)
        return
    statement = body[index]
    if isinstance(statement, If):
        child = statement.then_body if branch == "then" else statement.else_body
    elif isinstance(statement, While):
        child = statement.body
    elif isinstance(statement, Block):
        child = statement.body
    else:
        raise MinimizeError("statement path does not descend into a block")
    _delete_path(child, steps[1:])


def _collect_paths(
    body: list[Stmt],
    prefix: list[tuple[int, Optional[str]]],
    predicate,
) -> list[list[tuple[int, Optional[str]]]]:
    paths: list[list[tuple[int, Optional[str]]]] = []
    for index, statement in enumerate(body):
        if predicate(statement):
            paths.append(prefix + [(index, None)])
        if isinstance(statement, If):
            paths.extend(
                _collect_paths(
                    statement.then_body,
                    prefix + [(index, "then")],
                    predicate,
                )
            )
            paths.extend(
                _collect_paths(
                    statement.else_body,
                    prefix + [(index, "else")],
                    predicate,
                )
            )
        elif isinstance(statement, While):
            paths.extend(
                _collect_paths(
                    statement.body,
                    prefix + [(index, "while")],
                    predicate,
                )
            )
        elif isinstance(statement, Block):
            paths.extend(
                _collect_paths(
                    statement.body,
                    prefix + [(index, "body")],
                    predicate,
                )
            )
    return paths


@dataclass
class MinimizeOutcome:
    program: Program
    source: str
    original_source: str
    signature: dict[str, Any]
    before_lines: int
    after_lines: int
    before_functions: int
    after_functions: int
    attempts: int
    accepted: list[dict[str, Any]] = field(default_factory=list)
    final_detail: dict[str, Any] = field(default_factory=dict)

    def to_dict(self) -> dict[str, Any]:
        return {
            "before_lines": self.before_lines,
            "after_lines": self.after_lines,
            "before_functions": self.before_functions,
            "after_functions": self.after_functions,
            "attempts": self.attempts,
            "reduction_lines": self.before_lines - self.after_lines,
            "reduction_functions": self.before_functions - self.after_functions,
            "accepted": self.accepted,
            "signature": self.signature,
            "divergence_category": divergence_category(self.signature),
        }


def minimize_program(
    program: Program,
    signature: dict[str, Any],
    evaluator: Callable[[str], dict[str, Any]],
    max_attempts: int = 64,
) -> MinimizeOutcome:
    """Minimize a program at definition, block, and statement levels."""

    original_source = render_program(program)
    before_lines = len(original_source.splitlines())
    before_functions = program.function_count()
    current = program.copy()
    current_source = original_source
    attempts = 0
    accepted: list[dict[str, Any]] = []
    seen_sources: set[str] = {original_source}
    rejected_block_keys: set[tuple[str, str]] = set()
    final_detail: dict[str, Any] = {}

    def try_candidate(level: str, description: str, candidate: Program) -> bool:
        nonlocal current, current_source, attempts, final_detail
        candidate_source = render_program(candidate)
        if candidate_source in seen_sources:
            return False
        seen_sources.add(candidate_source)
        if attempts >= max_attempts:
            return False
        attempts += 1
        try:
            detail = evaluator(candidate_source)
        except Exception:
            return False
        if not detail.get("ok"):
            return False
        if not (detail.get("three_way") or {}).get("consistent"):
            return False
        if detail.get("signature") != signature:
            return False
        current = candidate
        current_source = candidate_source
        final_detail = detail
        accepted.append(
            {
                "level": level,
                "description": description,
                "lines": len(candidate_source.splitlines()),
                "functions": candidate.function_count(),
                "divergence_category": detail.get("divergence_category")
                or divergence_category(signature),
                "three_way_consistent": True,
            }
        )
        return True

    for _ in range(8):
        changed = False
        in_program = _called_functions(current)
        for index, function in enumerate(list(current.functions)):
            if function.name == "entry":
                continue
            if function.name in in_program:
                continue
            candidate = current.copy()
            del candidate.functions[index]
            if try_candidate(
                "definition",
                f"remove function {function.name}",
                candidate,
            ):
                changed = True
                break
        if not changed:
            for index, struct in enumerate(list(current.structs)):
                if _decl_referenced(current, struct.name):
                    continue
                candidate = current.copy()
                del candidate.structs[index]
                if try_candidate("definition", f"remove struct {struct.name}", candidate):
                    changed = True
                    break
        if changed:
            continue

        for function_index, function in enumerate(current.functions):
            paths = _collect_paths(
                function.body,
                [],
                lambda statement: isinstance(statement, (Block, If, While)),
            )
            for path in paths:
                try:
                    target = _get_path(function.body, path)
                except MinimizeError:
                    continue
                key = (function.name, repr(target))
                if key in rejected_block_keys:
                    continue
                candidate = current.copy()
                _delete_path(candidate.functions[function_index].body, path)
                description = f"remove block in {function.name} at {path}"
                if try_candidate("block", description, candidate):
                    changed = True
                    break
                rejected_block_keys.add(key)
            if changed:
                break
        if changed:
            continue

        for function_index, function in enumerate(current.functions):
            reads_anywhere: set[str] = set()
            for statement in function.body:
                reads_anywhere.update(collect_var_reads_exprs(statement))
            def removable(statement: Stmt) -> bool:
                if isinstance(statement, Assign):
                    return True
                if isinstance(statement, Let):
                    return statement.name not in reads_anywhere
                return False
            paths = _collect_paths(function.body, [], removable)
            for path in reversed(paths):
                candidate = current.copy()
                _delete_path(candidate.functions[function_index].body, path)
                description = f"remove statement in {function.name} at {path}"
                if try_candidate("statement", description, candidate):
                    changed = True
                    break
            if changed:
                break
        if not changed:
            break

    return MinimizeOutcome(
        program=current,
        source=current_source,
        original_source=original_source,
        signature=signature,
        before_lines=before_lines,
        after_lines=len(current_source.splitlines()),
        before_functions=before_functions,
        after_functions=current.function_count(),
        attempts=attempts,
        accepted=accepted,
        final_detail=final_detail,
    )


def collect_var_reads_exprs(statement: Stmt) -> set[str]:
    reads: set[str] = set()
    if isinstance(statement, Let):
        reads.update(collect_var_reads(statement.value))
    elif isinstance(statement, Assign):
        reads.update(collect_var_reads(statement.target))
        reads.update(collect_var_reads(statement.value))
    elif isinstance(statement, Return):
        reads.update(collect_var_reads(statement.value))
    elif isinstance(statement, If):
        reads.update(collect_var_reads(statement.condition))
        for child in statement.then_body:
            reads.update(collect_var_reads_exprs(child))
        for child in statement.else_body:
            reads.update(collect_var_reads_exprs(child))
    elif isinstance(statement, While):
        reads.update(collect_var_reads(statement.condition))
        for child in statement.body:
            reads.update(collect_var_reads_exprs(child))
    elif isinstance(statement, Block):
        for child in statement.body:
            reads.update(collect_var_reads_exprs(child))
    return reads
