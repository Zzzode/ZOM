"""Deterministic ZOM source renderer for Stage 2c generated programs."""

from __future__ import annotations

from typed_model import (
    ArrayLit,
    Assign,
    BINARY_SYMBOLS,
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
    Function,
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
)


def _indent(level: int) -> str:
    return "  " * level


def _is_atom(expr: Expr) -> bool:
    return isinstance(expr, (IntLit, BoolLit, Var, Call, Field, Index, TupleIndex, Deref, StructLit, TupleLit, ArrayLit, EnumLit, ErrorLit))


def render_expr(expr: Expr, level: int = 0) -> str:
    if isinstance(expr, IntLit):
        return str(expr.value)
    if isinstance(expr, BoolLit):
        return "true" if expr.value else "false"
    if isinstance(expr, Var):
        return expr.name
    if isinstance(expr, Binary):
        operator = BINARY_SYMBOLS[expr.op]
        return f"({render_expr(expr.left, level)} {operator} {render_expr(expr.right, level)})"
    if isinstance(expr, Unary):
        if expr.op == "not":
            return f"(!{render_expr(expr.operand, level)})"
        if expr.op == "neg":
            return f"(-{render_expr(expr.operand, level)})"
        raise ValueError(f"unsupported unary op: {expr.op}")
    if isinstance(expr, Field):
        base = render_expr(expr.base, level)
        return f"{base}.{expr.name}"
    if isinstance(expr, TupleIndex):
        base = render_expr(expr.base, level)
        return f"{base}.{expr.index}"
    if isinstance(expr, Index):
        base = render_expr(expr.base, level)
        index = render_expr(expr.index, level)
        return f"{base}[{index}]"
    if isinstance(expr, Call):
        args = ", ".join(render_expr(argument, level) for argument in expr.args)
        return f"{expr.name}({args})"
    if isinstance(expr, Borrow):
        place = render_expr(expr.place, level)
        if expr.kind == "mutable":
            return f"&mut {place}"
        if expr.kind == "shared":
            return f"&{place}"
        raise ValueError(f"unsupported borrow kind: {expr.kind}")
    if isinstance(expr, Deref):
        place = render_expr(expr.place, level)
        if _is_atom(expr.place):
            return f"*{place}"
        return f"*({place})"
    if isinstance(expr, StructLit):
        fields = ", ".join(f"{name}: {render_expr(value, level)}" for name, value in expr.fields)
        return f"{expr.name} {{ {fields} }}"
    if isinstance(expr, TupleLit):
        items = ", ".join(render_expr(item, level) for item in expr.items)
        return f"({items})"
    if isinstance(expr, ArrayLit):
        items = ", ".join(render_expr(item, level) for item in expr.items)
        return f"[{items}]"
    if isinstance(expr, EnumLit):
        if not expr.args:
            return f"{expr.enum_name}::{expr.variant}"
        args = ", ".join(render_expr(argument, level) for argument in expr.args)
        return f"{expr.enum_name}::{expr.variant}({args})"
    if isinstance(expr, ErrorLit):
        fields = ", ".join(f"{name}: {render_expr(value, level)}" for name, value in expr.fields)
        return f"{expr.name} {{ {fields} }}"
    if isinstance(expr, Propagate):
        inner = render_expr(expr.operand, level)
        if isinstance(expr.operand, (Var, Call, Field, Index, TupleIndex, Deref)):
            return f"{inner}?!"
        return f"({inner})?!"
    if isinstance(expr, ForceUnwrap):
        inner = render_expr(expr.operand, level)
        if isinstance(expr.operand, (Var, Call, Field, Index, TupleIndex, Deref)):
            return f"{inner}!!"
        return f"({inner})!!"
    if isinstance(expr, MatchExpr):
        lines = [f"match ({render_expr(expr.scrutinee, level)}) {{"]
        for arm in expr.arms:
            if arm.bindings:
                pattern = ", ".join(arm.bindings)
                lhs = f"{expr.enum_name}::{arm.variant}({pattern})"
            else:
                lhs = f"{expr.enum_name}::{arm.variant}"
            lines.append(
                f"{_indent(level + 1)}when {lhs} => {render_expr(arm.value, level + 1)};"
            )
        lines.append(f"{_indent(level)}}}")
        return "\n".join(lines)
    raise ValueError(f"unsupported expression: {type(expr).__name__}")


def _is_inline_expr(expr: Expr) -> bool:
    if isinstance(expr, MatchExpr):
        return False
    if isinstance(expr, Binary):
        return _is_inline_expr(expr.left) and _is_inline_expr(expr.right)
    if isinstance(expr, Unary):
        return _is_inline_expr(expr.operand)
    if isinstance(expr, Field):
        return _is_inline_expr(expr.base)
    if isinstance(expr, TupleIndex):
        return _is_inline_expr(expr.base)
    if isinstance(expr, Index):
        return _is_inline_expr(expr.base) and _is_inline_expr(expr.index)
    if isinstance(expr, Call):
        return all(_is_inline_expr(argument) for argument in expr.args)
    if isinstance(expr, Borrow):
        return _is_inline_expr(expr.place)
    if isinstance(expr, Deref):
        return _is_inline_expr(expr.place)
    if isinstance(expr, StructLit):
        return all(_is_inline_expr(value) for _, value in expr.fields)
    if isinstance(expr, TupleLit):
        return all(_is_inline_expr(item) for item in expr.items)
    if isinstance(expr, ArrayLit):
        return all(_is_inline_expr(item) for item in expr.items)
    if isinstance(expr, EnumLit):
        return all(_is_inline_expr(item) for item in expr.args)
    if isinstance(expr, ErrorLit):
        return all(_is_inline_expr(value) for _, value in expr.fields)
    if isinstance(expr, (Propagate, ForceUnwrap)):
        return _is_inline_expr(expr.operand)
    return True


def _simple_statement_text(statement: Stmt, level: int) -> str | None:
    if isinstance(statement, Let):
        prefix = f"{_indent(level)}mut {statement.name}" if statement.mutable else f"{_indent(level)}let {statement.name}"
        annotation = f": {statement.type_name}" if statement.type_name else ""
        if not _is_inline_expr(statement.value):
            return None
        return f"{prefix}{annotation} = {render_expr(statement.value, level)};"
    if isinstance(statement, Assign):
        if not _is_inline_expr(statement.target) or not _is_inline_expr(statement.value):
            return None
        return f"{_indent(level)}{render_expr(statement.target, level)} = {render_expr(statement.value, level)};"
    if isinstance(statement, Return):
        if not _is_inline_expr(statement.value):
            return None
        return f"{_indent(level)}return {render_expr(statement.value, level)};"
    if isinstance(statement, Break):
        return f"{_indent(level)}break;"
    if isinstance(statement, Continue):
        return f"{_indent(level)}continue;"
    return None


def _render_statements(body: list[Stmt], level: int, lines: list[str]) -> None:
    for statement in body:
        if isinstance(statement, Block):
            lines.append(f"{_indent(level)}{{")
            _render_statements(statement.body, level + 1, lines)
            lines.append(f"{_indent(level)}}}")
        elif isinstance(statement, If):
            lines.append(f"{_indent(level)}if ({render_expr(statement.condition, level)}) {{")
            _render_statements(statement.then_body, level + 1, lines)
            if statement.else_body:
                lines.append(f"{_indent(level)}}} else {{")
                _render_statements(statement.else_body, level + 1, lines)
            lines.append(f"{_indent(level)}}}")
        elif isinstance(statement, While):
            lines.append(f"{_indent(level)}while ({render_expr(statement.condition, level)}) {{")
            _render_statements(statement.body, level + 1, lines)
            lines.append(f"{_indent(level)}}}")
        else:
            text = _simple_statement_text(statement, level)
            if text is None:
                if isinstance(statement, Return):
                    lines.append(f"{_indent(level)}return {render_expr(statement.value, level)};")
                elif isinstance(statement, Let):
                    prefix = f"{_indent(level)}mut {statement.name}" if statement.mutable else f"{_indent(level)}let {statement.name}"
                    annotation = f": {statement.type_name}" if statement.type_name else ""
                    lines.append(f"{prefix}{annotation} = {render_expr(statement.value, level)};")
                elif isinstance(statement, Assign):
                    lines.append(
                        f"{_indent(level)}{render_expr(statement.target, level)} = "
                        f"{render_expr(statement.value, level)};"
                    )
                else:
                    raise ValueError(f"cannot render statement: {type(statement).__name__}")
                continue
            lines.append(text)


def _render_parameters(function: Function) -> str:
    return ", ".join(f"{parameter.name}: {parameter.type_name}" for parameter in function.params)


def _render_signature(function: Function) -> str:
    parameters = _render_parameters(function)
    signature = f"fn {function.name}({parameters}) -> {function.return_type}"
    if function.raises:
        signature += f" raises {function.raises}"
    return signature


def _render_function(function: Function, lines: list[str]) -> None:
    inline_parts: list[str] = []
    inline_ok = bool(function.body)
    for statement in function.body:
        if isinstance(statement, (If, While, Block)):
            inline_ok = False
            break
        text = _simple_statement_text(statement, 0)
        if text is None:
            inline_ok = False
            break
        inline_parts.append(text.strip())
    if inline_ok and len(" ".join(inline_parts)) <= 96:
        signature = _render_signature(function)
        lines.append(f"{signature} {{ {' '.join(inline_parts)} }}")
        return
    lines.append(f"{_render_signature(function)} {{")
    _render_statements(function.body, 1, lines)
    lines.append("}")


def render_program(program: Program) -> str:
    lines: list[str] = []
    for error in program.errors:
        fields = ", ".join(f"{name}: {type_name}" for name, type_name in error.fields)
        lines.append(f"error {error.name} {{ {fields} }}")
    for struct in program.structs:
        parts = [f"{name}: {type_name}" for name, type_name in struct.fields]
        if struct.trivial_deinit:
            parts.append("deinit() { }")
        lines.append(f"struct {struct.name} {{ {', '.join(parts)} }}")
    for enum in program.enums:
        variants = []
        for name, payload in enum.variants:
            if payload:
                variants.append(f"{name}({', '.join(payload)})")
            else:
                variants.append(name)
        lines.append(f"enum {enum.name} {{ {', '.join(variants)} }}")
    for function in program.functions:
        _render_function(function, lines)
    return "\n".join(lines) + "\n"
