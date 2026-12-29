"""Typed program model and safe integer range analysis for Stage 2c fuzzing."""

from __future__ import annotations

from dataclasses import dataclass, field
import copy
from typing import Any, Optional

ARITHMETIC_OPS = (
    "add",
    "sub",
    "mul",
    "div",
    "rem",
    "shl",
    "shr",
    "ushr",
    "and",
    "or",
    "xor",
)
BINARY_SYMBOLS = {
    "add": "+",
    "sub": "-",
    "mul": "*",
    "div": "/",
    "rem": "%",
    "shl": "<<",
    "shr": ">>",
    "ushr": ">>>",
    "and": "&",
    "or": "|",
    "xor": "^",
    "eq": "==",
    "ne": "!=",
    "lt": "<",
    "le": "<=",
    "gt": ">",
    "ge": ">=",
    "logic_and": "&&",
    "logic_or": "||",
}


@dataclass(frozen=True)
class IntRange:
    """Conservative non-negative integer range used to avoid signed overflow."""

    low: int
    high: int

    def __post_init__(self) -> None:
        if self.low < 0 or self.high < self.low:
            raise ValueError(f"invalid IntRange({self.low}, {self.high})")

    def add(self, other: "IntRange") -> "IntRange":
        return IntRange(self.low + other.low, self.high + other.high)

    def sub(self, other: "IntRange") -> "IntRange":
        if self.low < other.high:
            raise ValueError("unsafe subtraction could become negative")
        return IntRange(self.low - other.high, self.high - other.low)

    def mul(self, other: "IntRange") -> "IntRange":
        return IntRange(self.low * other.low, self.high * other.high)


@dataclass
class Expr:
    pass


@dataclass
class IntLit(Expr):
    value: int


@dataclass
class BoolLit(Expr):
    value: bool


@dataclass
class Var(Expr):
    name: str


@dataclass
class Binary(Expr):
    op: str
    left: Expr
    right: Expr


@dataclass
class Unary(Expr):
    op: str
    operand: Expr


@dataclass
class Field(Expr):
    base: Expr
    name: str


@dataclass
class TupleIndex(Expr):
    base: Expr
    index: int


@dataclass
class Index(Expr):
    base: Expr
    index: Expr


@dataclass
class Call(Expr):
    name: str
    args: list[Expr] = field(default_factory=list)


@dataclass
class Borrow(Expr):
    kind: str
    place: Expr


@dataclass
class Deref(Expr):
    place: Expr


@dataclass
class StructLit(Expr):
    name: str
    fields: list[tuple[str, Expr]]


@dataclass
class TupleLit(Expr):
    items: list[Expr]


@dataclass
class ArrayLit(Expr):
    items: list[Expr]


@dataclass
class EnumLit(Expr):
    enum_name: str
    variant: str
    args: list[Expr] = field(default_factory=list)


@dataclass
class ErrorLit(Expr):
    name: str
    fields: list[tuple[str, Expr]]


@dataclass
class Propagate(Expr):
    operand: Expr


@dataclass
class ForceUnwrap(Expr):
    operand: Expr


@dataclass
class MatchArm:
    variant: str
    bindings: list[str]
    value: Expr


@dataclass
class MatchExpr(Expr):
    scrutinee: Expr
    enum_name: str
    arms: list[MatchArm]


@dataclass
class Stmt:
    pass


@dataclass
class Let(Stmt):
    name: str
    type_name: Optional[str]
    mutable: bool
    value: Expr


@dataclass
class Assign(Stmt):
    target: Expr
    value: Expr


@dataclass
class Return(Stmt):
    value: Expr


@dataclass
class If(Stmt):
    condition: Expr
    then_body: list[Stmt]
    else_body: list[Stmt] = field(default_factory=list)


@dataclass
class While(Stmt):
    condition: Expr
    body: list[Stmt]


@dataclass
class Break(Stmt):
    pass


@dataclass
class Continue(Stmt):
    pass


@dataclass
class Block(Stmt):
    body: list[Stmt]


@dataclass
class Param:
    name: str
    type_name: str


@dataclass
class Function:
    name: str
    params: list[Param]
    return_type: str
    body: list[Stmt]
    raises: Optional[str] = None


@dataclass
class StructDecl:
    name: str
    fields: list[tuple[str, str]]
    trivial_deinit: bool = False


@dataclass
class EnumDecl:
    name: str
    variants: list[tuple[str, list[str]]]


@dataclass
class ErrorDecl:
    name: str
    fields: list[tuple[str, str]]


@dataclass
class Program:
    structs: list[StructDecl] = field(default_factory=list)
    enums: list[EnumDecl] = field(default_factory=list)
    errors: list[ErrorDecl] = field(default_factory=list)
    functions: list[Function] = field(default_factory=list)

    def copy(self) -> "Program":
        return copy.deepcopy(self)

    def function_count(self) -> int:
        count = len(self.functions)
        count += sum(1 for struct in self.structs if struct.trivial_deinit)
        return count


def range_of_i32(expr: Expr, env: dict[str, IntRange], width: int = 32) -> Optional[IntRange]:
    """Compute a conservative non-negative range for an i32 expression."""

    max_value = (1 << (width - 1)) - 1
    if isinstance(expr, IntLit):
        if expr.value < 0:
            return None
        result = IntRange(expr.value, expr.value)
    elif isinstance(expr, Var):
        result = env.get(expr.name)
        if result is None:
            return None
    elif isinstance(expr, Unary):
        if expr.op == "neg":
            return None
        return None
    elif isinstance(expr, Binary):
        left = range_of_i32(expr.left, env, width)
        right = range_of_i32(expr.right, env, width)
        if expr.op == "add":
            if left is not None and right is not None:
                result = left.add(right)
            elif left is not None:
                result = IntRange(0, max_value)
            else:
                return None
        elif expr.op == "sub":
            if left is None or right is None:
                return None
            try:
                result = left.sub(right)
            except ValueError:
                return None
        elif expr.op == "mul":
            if left is not None and right is not None:
                result = left.mul(right)
            else:
                return None
        elif expr.op == "div":
            if left is None or right is None or right.low < 1:
                return None
            result = IntRange(left.low // right.high, left.high // right.low)
        elif expr.op == "rem":
            if left is None or right is None or right.low < 1:
                return None
            result = IntRange(0, min(left.high, right.high - 1))
        elif expr.op == "shl":
            if left is None or right is None or right.high > 30:
                return None
            result = IntRange(left.low << right.low, left.high << right.high)
        elif expr.op == "shr" or expr.op == "ushr":
            if left is None or right is None or right.high > 30:
                return None
            result = IntRange(left.low >> right.high, left.high >> right.low)
        elif expr.op in ("and", "or", "xor"):
            if left is None or right is None:
                return None
            bound = max(left.high, right.high).bit_length()
            result = IntRange(0, (1 << max(1, bound)) - 1)
        else:
            return None
    elif isinstance(expr, Call):
        result = IntRange(0, max_value)
    elif isinstance(expr, ForceUnwrap):
        result = IntRange(0, max_value)
    elif isinstance(expr, Field):
        return None
    else:
        return None
    if result.high > max_value or result.low > max_value:
        return None
    return result


def validate_nonnegative_i32(expr: Expr, env: dict[str, IntRange]) -> bool:
    return range_of_i32(expr, env) is not None


def collect_var_reads(expr: Expr) -> set[str]:
    reads: set[str] = set()
    if isinstance(expr, Var):
        reads.add(expr.name)
    elif isinstance(expr, Binary):
        reads.update(collect_var_reads(expr.left))
        reads.update(collect_var_reads(expr.right))
    elif isinstance(expr, Unary):
        reads.update(collect_var_reads(expr.operand))
    elif isinstance(expr, (Field,)):
        reads.update(collect_var_reads(expr.base))
    elif isinstance(expr, TupleIndex):
        reads.update(collect_var_reads(expr.base))
    elif isinstance(expr, Index):
        reads.update(collect_var_reads(expr.base))
        reads.update(collect_var_reads(expr.index))
    elif isinstance(expr, Call):
        for argument in expr.args:
            reads.update(collect_var_reads(argument))
    elif isinstance(expr, Borrow):
        reads.update(collect_var_reads(expr.place))
    elif isinstance(expr, Deref):
        reads.update(collect_var_reads(expr.place))
    elif isinstance(expr, StructLit):
        for _, value in expr.fields:
            reads.update(collect_var_reads(value))
    elif isinstance(expr, TupleLit):
        for item in expr.items:
            reads.update(collect_var_reads(item))
    elif isinstance(expr, ArrayLit):
        for item in expr.items:
            reads.update(collect_var_reads(item))
    elif isinstance(expr, EnumLit):
        for item in expr.args:
            reads.update(collect_var_reads(item))
    elif isinstance(expr, ErrorLit):
        for _, value in expr.fields:
            reads.update(collect_var_reads(value))
    elif isinstance(expr, (Propagate, ForceUnwrap)):
        reads.update(collect_var_reads(expr.operand))
    elif isinstance(expr, MatchExpr):
        reads.update(collect_var_reads(expr.scrutinee))
        for arm in expr.arms:
            reads.update(collect_var_reads(arm.value))
    return reads


def check_ascii(text: str) -> None:
    text.encode("ascii")
