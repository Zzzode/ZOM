"""Ownership-aware planning and validation for Stage 2c generated programs."""

from __future__ import annotations

from dataclasses import dataclass
from typing import Optional

from typed_model import (
    ArrayLit,
    Assign,
    Binary,
    Block,
    BoolLit,
    Borrow,
    Break,
    Call,
    Continue,
    Deref,
    EnumLit,
    ErrorLit,
    Expr,
    Field,
    ForceUnwrap,
    If,
    Index,
    IntLit,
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


class OwnershipError(ValueError):
    """Raised when a generated program violates the modeled ownership rules."""


@dataclass
class VariableState:
    type_name: str
    mutable: bool = False
    reference_kind: Optional[str] = None
    linear: bool = False
    moved: bool = False
    borrow_target: Optional[str] = None


def _infer_type(program: Program, expr: Expr) -> str:
    if isinstance(expr, IntLit):
        return "i32"
    if isinstance(expr, BoolLit):
        return "bool"
    if isinstance(expr, StructLit):
        return expr.name
    if isinstance(expr, EnumLit):
        return expr.enum_name
    if isinstance(expr, ErrorLit):
        return expr.name
    if isinstance(expr, ArrayLit):
        return "fixed-array"
    if isinstance(expr, TupleLit):
        return "tuple"
    if isinstance(expr, Borrow):
        return "&mut i32" if expr.kind == "mutable" else "&i32"
    if isinstance(expr, Call):
        for function in program.functions:
            if function.name == expr.name:
                return function.return_type
        return "i32"
    if isinstance(expr, (Binary, Unary)):
        return "i32"
    if isinstance(expr, (Field, Index, Deref, ForceUnwrap, Propagate)):
        return "i32"
    if isinstance(expr, TupleIndex):
        return "i32"
    if isinstance(expr, MatchExpr):
        return "i32"
    return "unknown"


def _state_for_let(program: Program, statement: Let) -> VariableState:
    struct_map = {struct.name: struct for struct in program.structs}
    type_name = statement.type_name or _infer_type(program, statement.value)
    reference_kind = None
    if "&mut" in type_name:
        reference_kind = "mutable"
    elif "&" in type_name:
        reference_kind = "shared"
    return VariableState(
        type_name=type_name,
        mutable=statement.mutable,
        reference_kind=reference_kind,
        linear=type_name in struct_map and struct_map[type_name].trivial_deinit,
    )


def _active_borrows(
    declared: dict[str, VariableState],
) -> list[tuple[str, str, str]]:
    active: list[tuple[str, str, str]] = []
    for name, state in declared.items():
        if state.moved or state.borrow_target is None or state.reference_kind is None:
            continue
        active.append((name, state.borrow_target, state.reference_kind))
    return active


def _resolve_borrow_target(
    declared: dict[str, VariableState], target: Expr
) -> tuple[str, Optional[str]]:
    if isinstance(target, Var):
        state = declared.get(target.name)
        if state is None:
            raise OwnershipError(f"borrow of undeclared variable {target.name}")
        if state.moved:
            raise OwnershipError(f"borrow of moved variable {target.name}")
        if state.reference_kind == "mutable":
            return state.borrow_target or target.name, target.name
        if state.reference_kind == "shared":
            raise OwnershipError("cannot mutably borrow through shared reference")
        return target.name, None
    if isinstance(target, Deref) and isinstance(target.place, Var):
        state = declared.get(target.place.name)
        if state is None:
            raise OwnershipError(f"dereference of undeclared variable {target.place.name}")
        if state.moved:
            raise OwnershipError(f"use of moved value {target.place.name}")
        if state.reference_kind != "mutable":
            raise OwnershipError("reborrow requires a mutable reference")
        if state.borrow_target is None:
            raise OwnershipError("reborrow parent lacks a borrow target")
        return state.borrow_target, target.place.name
    raise OwnershipError("unsupported borrow or reborrow target")


def _check_statement(
    program: Program,
    function_name: str,
    declared: dict[str, VariableState],
    statement: Stmt,
) -> None:
    if isinstance(statement, Let):
        for name in collect_var_reads(statement.value):
            state = declared.get(name)
            if state is not None and state.moved:
                raise OwnershipError(f"{function_name}: use of moved value {name}")
        state = _state_for_let(program, statement)
        if isinstance(statement.value, Borrow):
            target_root, target_var = _resolve_borrow_target(declared, statement.value.place)
            active = _active_borrows(declared)
            is_reborrow = isinstance(statement.value.place, Deref)
            for ref_name, root, kind in active:
                if root != target_root:
                    continue
                if is_reborrow and target_var == ref_name:
                    continue
                if kind == "mutable" and statement.value.kind in ("shared", "mutable"):
                    raise OwnershipError(
                        f"{function_name}: borrow conflict on {target_root}"
                    )
                if statement.value.kind == "mutable" and kind in ("shared", "mutable"):
                    raise OwnershipError(
                        f"{function_name}: mutable borrow conflict on {target_root}"
                    )
                if statement.value.kind == "shared" and kind == "mutable":
                    raise OwnershipError(
                        f"{function_name}: shared borrow conflict on {target_root}"
                    )
            state.borrow_target = target_root
        declared[statement.name] = state
        _check_call_moves(program, function_name, declared, statement.value)
        return
    if isinstance(statement, Assign):
        for name in collect_var_reads(statement.value) | collect_var_reads(statement.target):
            state = declared.get(name)
            if state is not None and state.moved:
                raise OwnershipError(f"{function_name}: use of moved value {name}")
        if isinstance(statement.target, Var):
            state = declared.get(statement.target.name)
            if state is not None and not state.mutable:
                raise OwnershipError(
                    f"{function_name}: assignment to immutable variable {statement.target.name}"
                )
        _check_call_moves(program, function_name, declared, statement.value)
        return
    if isinstance(statement, Return):
        for name in collect_var_reads(statement.value):
            state = declared.get(name)
            if state is not None and state.moved:
                raise OwnershipError(f"{function_name}: use of moved value {name}")
        _check_call_moves(program, function_name, declared, statement.value)
        return
    if isinstance(statement, If):
        for name in collect_var_reads(statement.condition):
            state = declared.get(name)
            if state is not None and state.moved:
                raise OwnershipError(f"{function_name}: use of moved value {name}")
        _check_call_moves(program, function_name, declared, statement.condition)
        for branch in (statement.then_body, statement.else_body):
            branch_declared = {
                name: VariableState(**vars(state)) for name, state in declared.items()
            }
            for child in branch:
                _check_statement(program, function_name, branch_declared, child)
            _apply_branch_moves(declared, branch_declared)
        return
    if isinstance(statement, While):
        for name in collect_var_reads(statement.condition):
            state = declared.get(name)
            if state is not None and state.moved:
                raise OwnershipError(f"{function_name}: use of moved value {name}")
        branch_declared = {
            name: VariableState(**vars(state)) for name, state in declared.items()
        }
        for child in statement.body:
            _check_statement(program, function_name, branch_declared, child)
        return
    if isinstance(statement, Block):
        branch_declared = {
            name: VariableState(**vars(state)) for name, state in declared.items()
        }
        for child in statement.body:
            _check_statement(program, function_name, branch_declared, child)
        return
    if isinstance(statement, (Break, Continue)):
        return
    raise OwnershipError(f"unknown statement node: {type(statement).__name__}")


def _apply_branch_moves(
    declared: dict[str, VariableState], branch_declared: dict[str, VariableState]
) -> None:
    for name, state in branch_declared.items():
        if name in declared and state.moved:
            declared[name].moved = True


def _check_call_moves(
    program: Program,
    function_name: str,
    declared: dict[str, VariableState],
    expr: Expr,
) -> None:
    if isinstance(expr, Call):
        for argument in expr.args:
            if isinstance(argument, Var):
                state = declared.get(argument.name)
                if state is None:
                    continue
                if state.moved:
                    raise OwnershipError(
                        f"{function_name}: use of moved value {argument.name}"
                    )
                if state.reference_kind == "mutable" or state.linear:
                    state.moved = True
                    continue
            _check_call_moves(program, function_name, declared, argument)
        return
    if isinstance(expr, Borrow):
        _check_call_moves(program, function_name, declared, expr.place)
        return
    if isinstance(expr, Deref):
        _check_call_moves(program, function_name, declared, expr.place)
        return
    if isinstance(expr, Binary):
        _check_call_moves(program, function_name, declared, expr.left)
        _check_call_moves(program, function_name, declared, expr.right)
    elif isinstance(expr, Unary):
        _check_call_moves(program, function_name, declared, expr.operand)
    elif isinstance(expr, Field):
        _check_call_moves(program, function_name, declared, expr.base)
    elif isinstance(expr, TupleIndex):
        _check_call_moves(program, function_name, declared, expr.base)
    elif isinstance(expr, Index):
        _check_call_moves(program, function_name, declared, expr.base)
        _check_call_moves(program, function_name, declared, expr.index)
    elif isinstance(expr, StructLit):
        for _, value in expr.fields:
            _check_call_moves(program, function_name, declared, value)
    elif isinstance(expr, (TupleLit, ArrayLit)):
        for item in expr.items:
            _check_call_moves(program, function_name, declared, item)
    elif isinstance(expr, EnumLit):
        for item in expr.args:
            _check_call_moves(program, function_name, declared, item)
    elif isinstance(expr, ErrorLit):
        for _, value in expr.fields:
            _check_call_moves(program, function_name, declared, value)
    elif isinstance(expr, (Propagate, ForceUnwrap)):
        _check_call_moves(program, function_name, declared, expr.operand)
    elif isinstance(expr, MatchExpr):
        _check_call_moves(program, function_name, declared, expr.scrutinee)
        for arm in expr.arms:
            _check_call_moves(program, function_name, declared, arm.value)


def validate_program(program: Program) -> None:
    """Validate borrow/reborrow/move ordering in all generated functions."""

    entry_functions = [function for function in program.functions if function.name == "entry"]
    if len(entry_functions) != 1:
        raise OwnershipError("generated program must contain exactly one entry function")
    for function in program.functions:
        declared: dict[str, VariableState] = {}
        for parameter in function.params:
            declared[parameter.name] = VariableState(type_name=parameter.type_name)
        for statement in function.body:
            _check_statement(program, function.name, declared, statement)
