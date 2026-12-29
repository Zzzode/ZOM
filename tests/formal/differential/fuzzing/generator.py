"""Deterministic integer-seed typed and ownership-aware ZOM program generator."""

from __future__ import annotations

import hashlib
import random
from typing import Optional

from ownership_model import validate_program
from render import render_program
from typed_model import (
    ARITHMETIC_OPS,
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
    EnumDecl,
    EnumLit,
    ErrorDecl,
    ErrorLit,
    Field,
    ForceUnwrap,
    Function,
    If,
    Index,
    IntLit,
    Let,
    MatchArm,
    MatchExpr,
    Param,
    Program,
    Propagate,
    Return,
    StructDecl,
    StructLit,
    TupleIndex,
    TupleLit,
    Unary,
    Var,
    While,
    IntRange,
    check_ascii,
    range_of_i32,
    validate_nonnegative_i32,
)

PROFILES = (
    "arithmetic",
    "comparisons-branches",
    "ownership-move-deinit",
    "error-union",
    "bitwise-shifts",
    "loops-control",
    "aggregates",
    "enums-match",
    "calls-recursion",
    "panic-unwrap",
)

PROFILE_TAGS = {
    "arithmetic": ["arithmetic", "div", "mul", "rem", "safe-range", "sub"],
    "bitwise-shifts": ["and", "bitwise", "or", "shl", "shr", "ushr", "xor"],
    "comparisons-branches": ["branches", "comparisons", "eq", "ge", "gt", "le", "lt", "ne"],
    "loops-control": ["break", "continue", "loop", "while"],
    "aggregates": ["array", "fixed-array", "struct", "tuple"],
    "enums-match": ["active-tag", "enum", "match"],
    "calls-recursion": ["calls", "direct-call", "recursion"],
    "ownership-move-deinit": [
        "borrow",
        "deinit",
        "move",
        "mutable-borrow",
        "reborrow",
        "shared-borrow",
    ],
    "error-union": ["error-union", "propagate", "success-chain"],
    "panic-unwrap": ["error-union", "forced-unwrap", "panic-101"],
}

PROFILE_CONTRACTS = {profile: f"{profile}.json" for profile in PROFILES}

PANIC_PROFILES = {"panic-unwrap"}


class GeneratorRangeError(ValueError):
    """Raised when generated arithmetic cannot be proven within safe i32 bounds."""


def _mixed_seed(seed: int, profile: str, stream: str = "program") -> int:
    payload = f"zom-stage2c-seed:{profile}:{stream}:{seed}".encode("ascii")
    return int.from_bytes(hashlib.sha256(payload).digest()[:8], "big")


def _rng(seed: int, profile: str, stream: str = "program") -> random.Random:
    return random.Random(_mixed_seed(seed, profile, stream))


def _bounded_i32(expr, env: dict[str, IntRange], context: str) -> IntRange:
    if not validate_nonnegative_i32(expr, env):
        raise GeneratorRangeError(
            f"{context}: range analysis could not prove non-negative i32 bounds"
        )
    span = range_of_i32(expr, env)
    if span is None:
        raise GeneratorRangeError(f"{context}: range analysis returned no i32 bounds")
    return span


def _checked_binary(
    op: str,
    left,
    right,
    env: dict[str, IntRange],
    context: str,
) -> Binary:
    if op not in ARITHMETIC_OPS:
        raise GeneratorRangeError(f"{context}: unsupported arithmetic operator {op}")
    left_span = _bounded_i32(left, env, f"{context} left operand")
    right_span = _bounded_i32(right, env, f"{context} right operand")
    if op in ("div", "rem") and right_span.low < 1:
        raise GeneratorRangeError(f"{context}: divisor range includes zero")
    if op in ("shl", "shr", "ushr") and right_span.high > 30:
        raise GeneratorRangeError(f"{context}: shift amount exceeds 30")
    expression = Binary(op, left, right)
    _bounded_i32(expression, env, context)
    return expression


def profile_for_seed(seed: int) -> str:
    return PROFILES[(seed - 1) % len(PROFILES)]


def expected_mode_for(profile: str) -> str:
    return "panic-forced-unwrap" if profile in PANIC_PROFILES else "normal"


def feature_tags_for(profile: str) -> list[str]:
    return list(PROFILE_TAGS[profile])


def coverage_contract_for(profile: str) -> str:
    return PROFILE_CONTRACTS[profile]


def _guard_seed_decl() -> StructDecl:
    return StructDecl("Guard", [("value", "i32")], trivial_deinit=True)


def _bump_function() -> Function:
    return Function(
        "bump",
        [Param("p", "&mut i32")],
        "i32",
        [
            Assign(Deref(Var("p")), Binary("add", Deref(Var("p")), IntLit(1))),
            Return(Deref(Var("p"))),
        ],
    )


def _common_prologue(rng: random.Random) -> list:
    slot_value = rng.randint(2, 9)
    inner_value = rng.randint(1, 9)
    return [
        Let("slot", "i32", True, IntLit(slot_value)),
        Let("r", "&mut i32", False, Borrow("mutable", Var("slot"))),
        Let(
            "borrowed",
            "i32",
            False,
            Call("bump", [Borrow("mutable", Deref(Var("r")))]),
        ),
        Block(
            [
                Let(
                    "inner",
                    None,
                    False,
                    StructLit("Guard", [("value", IntLit(inner_value))]),
                ),
                Let("gv", "i32", False, Field(Var("inner"), "value")),
            ]
        ),
    ]


def _prologue_env(prologue: list) -> dict[str, IntRange]:
    env: dict[str, IntRange] = {}
    if prologue:
        first = prologue[0]
        if isinstance(first, Let) and isinstance(first.value, IntLit):
            slot = first.value.value
            env["slot"] = IntRange(slot, slot)
            env["borrowed"] = IntRange(slot + 1, slot + 1)
    env["borrowed"] = env.get("borrowed", IntRange(0, 0))
    return env


def _mod101(expr) -> Binary:
    return Binary("rem", expr, IntLit(101))


def _base_program(entry_body: list, extra_functions: Optional[list] = None) -> Program:
    functions = [_bump_function()]
    if extra_functions:
        functions.extend(extra_functions)
    functions.append(Function("entry", [], "i32", entry_body))
    return Program(structs=[_guard_seed_decl()], functions=functions)


def _build_arithmetic(seed: int, limited: bool) -> Program:
    rng = _rng(seed, "arithmetic")
    factor = rng.randint(2, 5)
    base = rng.randint(3, 12)
    add_c = rng.randint(4, 15)
    sub_c = rng.randint(1, 3)
    div_c = rng.randint(2, 5)
    rem_c = rng.randint(3, 7)
    mul_c = rng.randint(2, 4)
    dead_a = rng.randint(1, 9)
    prologue = _common_prologue(rng)
    env = _prologue_env(prologue)
    env["base"] = _bounded_i32(IntLit(base), env, "arithmetic.base")
    added_expr = _checked_binary("add", Var("base"), IntLit(add_c), env, "arithmetic.added")
    env["added"] = _bounded_i32(added_expr, env, "arithmetic.added")
    trimmed_expr = _checked_binary("sub", Var("added"), IntLit(sub_c), env, "arithmetic.trimmed")
    env["trimmed"] = _bounded_i32(trimmed_expr, env, "arithmetic.trimmed")
    scaled_expr = _checked_binary("mul", Var("trimmed"), IntLit(mul_c), env, "arithmetic.scaled")
    env["scaled"] = _bounded_i32(scaled_expr, env, "arithmetic.scaled")
    divided_expr = _checked_binary("div", Var("scaled"), IntLit(div_c), env, "arithmetic.divided")
    env["divided"] = _bounded_i32(divided_expr, env, "arithmetic.divided")
    reduced_expr = _checked_binary("rem", Var("divided"), IntLit(rem_c), env, "arithmetic.reduced")
    env["reduced"] = _bounded_i32(reduced_expr, env, "arithmetic.reduced")
    compute_env = {"x": env["reduced"]}
    compute_expr = _checked_binary(
        "mul", Var("x"), IntLit(factor), compute_env, "arithmetic.compute"
    )
    compute_span = _bounded_i32(compute_expr, compute_env, "arithmetic.compute")
    env["called"] = compute_span
    sum_first = _checked_binary(
        "add", Var("called"), Var("borrowed"), env, "arithmetic.summed.first"
    )
    env["sum_first"] = _bounded_i32(sum_first, env, "arithmetic.summed.first")
    summed_expr = _checked_binary(
        "add", sum_first, IntLit(1), env, "arithmetic.summed.second"
    )
    env["summed"] = _bounded_i32(summed_expr, env, "arithmetic.summed.second")
    total_expr = _checked_binary(
        "rem", Var("summed"), IntLit(101), env, "arithmetic.total"
    )
    compute = Function(
        "compute",
        [Param("x", "i32")],
        "i32",
        [Return(compute_expr)],
    )
    unused_helper = Function(
        "unused_helper",
        [Param("y", "i32")],
        "i32",
        [Return(Binary("add", Var("y"), IntLit(1)))],
    )
    body = list(prologue)
    body.extend(
        [
            Let("base", "i32", False, IntLit(base)),
            Let("added", "i32", False, added_expr),
            Let("trimmed", "i32", False, trimmed_expr),
            Let("scaled", "i32", False, scaled_expr),
            Let("divided", "i32", False, divided_expr),
            Let("reduced", "i32", False, reduced_expr),
            Let("called", "i32", False, Call("compute", [Var("reduced")])),
            Block(
                [
                    Let("dead_a", "i32", False, IntLit(dead_a)),
                    Let(
                        "dead_b",
                        "i32",
                        False,
                        _checked_binary(
                            "add",
                            Var("dead_a"),
                            IntLit(2),
                            {"dead_a": IntRange(dead_a, dead_a)},
                            "arithmetic.dead_b",
                        ),
                    ),
                ]
            ),
            Let("dead_flag", "i32", False, IntLit(dead_a + 1)),
            Let("summed", "i32", False, summed_expr),
            Let("total", "i32", False, total_expr),
            Return(Var("total")),
        ]
    )
    return _base_program(body, [compute, unused_helper])

def _build_bitwise(seed: int, limited: bool) -> Program:
    rng = _rng(seed, "bitwise-shifts")
    a = rng.randint(1, 200)
    b = rng.randint(1, 200)
    or_c = rng.randint(1, 60)
    xor_c = rng.randint(1, 60)
    shl_c = rng.randint(1, 3)
    shr_c = rng.randint(1, 2)
    ushr_c = rng.randint(1, 2)
    and_mask = rng.randint(3, 15)
    or_mask = rng.randint(1, 7)
    prologue = _common_prologue(rng)
    env = _prologue_env(prologue)
    env["a"] = _bounded_i32(IntLit(a), env, "bitwise.a")
    env["b"] = _bounded_i32(IntLit(b), env, "bitwise.b")
    and_expr = _checked_binary("and", Var("a"), Var("b"), env, "bitwise.and")
    env["and_v"] = _bounded_i32(and_expr, env, "bitwise.and")
    or_expr = _checked_binary("or", Var("and_v"), IntLit(or_c), env, "bitwise.or")
    env["or_v"] = _bounded_i32(or_expr, env, "bitwise.or")
    xor_expr = _checked_binary("xor", Var("or_v"), IntLit(xor_c), env, "bitwise.xor")
    env["xor_v"] = _bounded_i32(xor_expr, env, "bitwise.xor")
    shl_expr = _checked_binary("shl", Var("xor_v"), IntLit(shl_c), env, "bitwise.shl")
    env["shl_v"] = _bounded_i32(shl_expr, env, "bitwise.shl")
    shr_expr = _checked_binary("shr", Var("shl_v"), IntLit(shr_c), env, "bitwise.shr")
    env["shr_v"] = _bounded_i32(shr_expr, env, "bitwise.shr")
    ushr_expr = _checked_binary("ushr", Var("shr_v"), IntLit(ushr_c), env, "bitwise.ushr")
    env["ushr_v"] = _bounded_i32(ushr_expr, env, "bitwise.ushr")
    helper_env = {"x": env["ushr_v"]}
    helper_and = _checked_binary("and", Var("x"), IntLit(and_mask), helper_env, "bitwise.helper.and")
    helper_or = _checked_binary("or", helper_and, IntLit(or_mask), helper_env, "bitwise.helper.or")
    helper_span = _bounded_i32(helper_or, helper_env, "bitwise.helper.result")
    env["called"] = helper_span
    sum_first = _checked_binary(
        "add", Var("called"), Var("borrowed"), env, "bitwise.summed.first"
    )
    env["sum_first"] = _bounded_i32(sum_first, env, "bitwise.summed.first")
    summed_expr = _checked_binary(
        "add", sum_first, IntLit(1), env, "bitwise.summed.second"
    )
    env["summed"] = _bounded_i32(summed_expr, env, "bitwise.summed.second")
    total_expr = _checked_binary(
        "rem", Var("summed"), IntLit(101), env, "bitwise.total"
    )
    helper = Function(
        "mix_bits",
        [Param("x", "i32")],
        "i32",
        [Return(helper_or)],
    )
    body = list(prologue)
    body.extend(
        [
            Let("a", "i32", False, IntLit(a)),
            Let("b", "i32", False, IntLit(b)),
            Let("and_v", "i32", False, and_expr),
            Let("or_v", "i32", False, or_expr),
            Let("xor_v", "i32", False, xor_expr),
            Let("shl_v", "i32", False, shl_expr),
            Let("shr_v", "i32", False, shr_expr),
            Let("ushr_v", "i32", False, ushr_expr),
            Let("called", "i32", False, Call("mix_bits", [Var("ushr_v")])),
            Let("summed", "i32", False, summed_expr),
            Let("total", "i32", False, total_expr),
            Return(Var("total")),
        ]
    )
    return _base_program(body, [helper])

def _build_comparisons(seed: int, limited: bool) -> Program:
    rng = _rng(seed, "comparisons-branches")
    a = rng.randint(6, 30)
    b = rng.randint(1, a - 1)
    pick = Function(
        "pick",
        [Param("flag", "bool"), Param("left", "i32"), Param("right", "i32")],
        "i32",
        [
            If(
                Var("flag"),
                [Return(Var("left"))],
                [Return(Var("right"))],
            )
        ],
    )
    body = _common_prologue(rng)
    body.extend(
        [
            Let("a", "i32", False, IntLit(a)),
            Let("b", "i32", False, IntLit(b)),
            Let("lt_v", "bool", False, Binary("lt", Var("a"), Var("b"))),
            Let("le_v", "bool", False, Binary("le", Var("a"), Var("b"))),
            Let("gt_v", "bool", False, Binary("gt", Var("a"), Var("b"))),
            Let("ge_v", "bool", False, Binary("ge", Var("a"), Var("b"))),
            Let("eq_v", "bool", False, Binary("eq", Var("a"), Var("b"))),
            Let("ne_v", "bool", False, Binary("ne", Var("a"), Var("b"))),
            Let(
                "logic_v",
                "bool",
                False,
                Binary(
                    "logic_and",
                    Binary("logic_or", Var("lt_v"), Var("gt_v")),
                    Unary("not", Var("eq_v")),
                ),
            ),
            Let(
                "p1",
                "i32",
                False,
                Call("pick", [Var("logic_v"), Var("a"), Var("b")]),
            ),
            Let(
                "p2",
                "i32",
                False,
                Call("pick", [Var("ne_v"), Var("p1"), Var("b")]),
            ),
            Let("chosen", "i32", True, IntLit(0)),
            If(Var("ge_v"), [Assign(Var("chosen"), Var("p2"))], [Assign(Var("chosen"), Var("p1"))]),
            Let(
                "summed",
                "i32",
                False,
                Binary("add", Binary("add", Var("chosen"), Var("borrowed")), IntLit(1)),
            ),
            Let("total", "i32", False, _mod101(Var("summed"))),
            Return(Var("total")),
        ]
    )
    return _base_program(body, [pick])


def _build_loops(seed: int, limited: bool) -> Program:
    rng = _rng(seed, "loops-control")
    bound = rng.randint(5, 6) if limited else rng.randint(5, 8)
    skip_at = rng.randint(2, 3)
    stop_at = rng.randint(skip_at + 1, bound)
    scan_env = {
        "bound": IntRange(bound, bound),
        "i": IntRange(0, bound),
        "total": IntRange(0, bound * bound),
    }
    increment_expr = _checked_binary(
        "add", Var("i"), IntLit(1), scan_env, "loops.scan.increment"
    )
    accumulate_expr = _checked_binary(
        "add", Var("total"), Var("i"), scan_env, "loops.scan.total"
    )
    scan = Function(
        "scan",
        [Param("bound", "i32")],
        "i32",
        [
            Let("i", "i32", True, IntLit(0)),
            Let("total", "i32", True, IntLit(0)),
            While(
                Binary("lt", Var("i"), Var("bound")),
                [
                    Assign(Var("i"), increment_expr),
                    If(Binary("eq", Var("i"), IntLit(skip_at)), [Continue()]),
                    If(Binary("eq", Var("i"), IntLit(stop_at)), [Break()]),
                    Assign(Var("total"), accumulate_expr),
                ],
            ),
            Return(Var("total")),
        ],
    )
    prologue = _common_prologue(rng)
    env = _prologue_env(prologue)
    env["scanned"] = IntRange(0, bound * bound)
    first_sum = _checked_binary(
        "add", Var("scanned"), Var("borrowed"), env, "loops.summed.first"
    )
    env["first_sum"] = _bounded_i32(first_sum, env, "loops.summed.first")
    summed_expr = _checked_binary(
        "add", first_sum, IntLit(1), env, "loops.summed.second"
    )
    env["summed"] = _bounded_i32(summed_expr, env, "loops.summed.second")
    total_expr = _checked_binary("rem", Var("summed"), IntLit(101), env, "loops.total")
    body = list(prologue)
    body.extend(
        [
            Let("scanned", "i32", False, Call("scan", [IntLit(bound)])),
            Let("summed", "i32", False, summed_expr),
            Let("total", "i32", False, total_expr),
            Return(Var("total")),
        ]
    )
    return _base_program(body, [scan])


def _build_aggregates(seed: int, limited: bool) -> Program:
    rng = _rng(seed, "aggregates")
    values = [rng.randint(1, 9) for _ in range(6)]
    holder = StructDecl(
        "Holder",
        [("values", "[i32; 3]"), ("tag", "i32")],
    )
    total_fn = Function(
        "total",
        [Param("holder", "Holder")],
        "i32",
        [
            Return(
                Binary(
                    "add",
                    Binary(
                        "add",
                        Index(Field(Var("holder"), "values"), IntLit(0)),
                        Index(Field(Var("holder"), "values"), IntLit(2)),
                    ),
                    Field(Var("holder"), "tag"),
                )
            )
        ],
    )
    body = _common_prologue(rng)
    body.extend(
        [
            Let(
                "arr",
                "[i32; 4]",
                True,
                ArrayLit([IntLit(values[0]), IntLit(values[1]), IntLit(values[2]), IntLit(values[3])]),
            ),
            Let(
                "holder",
                None,
                False,
                StructLit(
                    "Holder",
                    [
                        ("values", ArrayLit([IntLit(values[0]), IntLit(values[1]), IntLit(values[2])])),
                        ("tag", IntLit(values[3])),
                    ],
                ),
            ),
            Let("first", "i32", False, Call("total", [Var("holder")])),
            Let("t", None, False, TupleLit([IntLit(values[4]), IntLit(values[5])])),
            Let(
                "pair_sum",
                "i32",
                False,
                Binary(
                    "add",
                    TupleIndex(Var("t"), 0),
                    TupleIndex(Var("t"), 1),
                ),
            ),
            Let("u", None, False, TupleLit([Var("t"), IntLit(values[2])])),
            Let(
                "nested",
                "i32",
                False,
                Binary(
                    "add",
                    TupleIndex(TupleIndex(Var("u"), 0), 1),
                    TupleIndex(Var("u"), 1),
                ),
            ),
            Let("idx", "i32", False, IntLit(1)),
            Assign(Index(Var("arr"), Var("idx")), IntLit(values[5])),
            Let("array_val", "i32", False, Index(Var("arr"), Var("idx"))),
            Let(
                "summed",
                "i32",
                False,
                Binary(
                    "add",
                    Binary(
                        "add",
                        Binary(
                            "add",
                            Binary("add", Var("first"), Var("pair_sum")),
                            Var("nested"),
                        ),
                        Var("array_val"),
                    ),
                    Var("borrowed"),
                ),
            ),
            Let("total", "i32", False, _mod101(Var("summed"))),
            Return(Var("total")),
        ]
    )
    program = Program(
        structs=[_guard_seed_decl(), holder],
        functions=[_bump_function(), total_fn, Function("entry", [], "i32", body)],
    )
    return program


def _build_enums(seed: int, limited: bool) -> Program:
    rng = _rng(seed, "enums-match")
    circle_payload = rng.randint(2, 5)
    rect_left = rng.randint(2, 4)
    rect_right = rng.randint(3, 5)
    switch_circle = rng.randint(1, 4)
    switch_left = rng.randint(2, 4)
    switch_right = rng.randint(3, 5)
    shape = EnumDecl(
        "Shape",
        [("Point", []), ("Circle", ["i32"]), ("Rect", ["i32", "i32"])],
    )
    area = Function(
        "area",
        [Param("shape", "Shape")],
        "i32",
        [
            Return(
                MatchExpr(
                    Var("shape"),
                    "Shape",
                    [
                        MatchArm("Point", [], IntLit(0)),
                        MatchArm("Circle", ["r"], Binary("mul", IntLit(3), Var("r"))),
                        MatchArm("Rect", ["w", "h"], Binary("add", Var("w"), Var("h"))),
                    ],
                )
            )
        ],
    )
    body = _common_prologue(rng)
    body.extend(
        [
            Let("a", None, False, EnumLit("Shape", "Circle", [IntLit(circle_payload)])),
            Let(
                "b",
                None,
                False,
                EnumLit("Shape", "Rect", [IntLit(rect_left), IntLit(rect_right)]),
            ),
            Let("c", None, False, EnumLit("Shape", "Point", [])),
            Let("s1", "i32", False, Call("area", [Var("a")])),
            Let("s2", "i32", False, Call("area", [Var("b")])),
            Let("s3", "i32", False, Call("area", [Var("c")])),
            Let("current", "Shape", True, EnumLit("Shape", "Point", [])),
            Assign(Var("current"), EnumLit("Shape", "Circle", [IntLit(switch_circle)])),
            Let("s4", "i32", False, Call("area", [Var("current")])),
            Assign(
                Var("current"),
                EnumLit("Shape", "Rect", [IntLit(switch_left), IntLit(switch_right)]),
            ),
            Let("s5", "i32", False, Call("area", [Var("current")])),
            Let(
                "summed",
                "i32",
                False,
                Binary(
                    "add",
                    Binary(
                        "add",
                        Binary(
                            "add",
                            Binary("add", Var("s1"), Var("s2")),
                            Var("s3"),
                        ),
                        Binary("add", Var("s4"), Var("s5")),
                    ),
                    Var("borrowed"),
                ),
            ),
            Let("total", "i32", False, _mod101(Var("summed"))),
            Return(Var("total")),
        ]
    )
    program = Program(
        structs=[_guard_seed_decl()],
        enums=[shape],
        functions=[_bump_function(), area, Function("entry", [], "i32", body)],
    )
    return program


def _build_calls(seed: int, limited: bool) -> Program:
    rng = _rng(seed, "calls-recursion")
    bias = rng.randint(1, 4)
    arg_value = rng.randint(2, 5)
    recursion_input = rng.randint(3, 4) if limited else rng.randint(3, 5)
    add3 = Function(
        "add3",
        [Param("a", "i32"), Param("b", "i32"), Param("c", "i32")],
        "i32",
        [Return(Binary("add", Binary("add", Var("a"), Var("b")), Var("c")))],
    )
    twice = Function(
        "twice",
        [Param("x", "i32")],
        "i32",
        [Return(Call("add3", [Var("x"), Var("x"), IntLit(bias)]))],
    )
    fact = Function(
        "fact",
        [Param("n", "i32")],
        "i32",
        [
            If(
                Binary("le", Var("n"), IntLit(1)),
                [Return(IntLit(1))],
            ),
            Return(
                Binary(
                    "mul",
                    Var("n"),
                    Call("fact", [Binary("sub", Var("n"), IntLit(1))]),
                )
            ),
        ],
    )
    body = _common_prologue(rng)
    body.extend(
        [
            Let("t", "i32", False, Call("twice", [IntLit(arg_value)])),
            Let("f", "i32", False, Call("fact", [IntLit(recursion_input)])),
            Let(
                "summed",
                "i32",
                False,
                Binary(
                    "add",
                    Binary("add", Binary("add", Var("t"), Var("f")), Var("borrowed")),
                    IntLit(1),
                ),
            ),
            Let("total", "i32", False, _mod101(Var("summed"))),
            Return(Var("total")),
        ]
    )
    return _base_program(body, [add3, twice, fact])


def _build_ownership(seed: int, limited: bool) -> Program:
    rng = _rng(seed, "ownership-move-deinit")
    dead_seed = rng.randint(1, 9)
    read_val = Function(
        "read_val",
        [Param("p", "&i32")],
        "i32",
        [Return(Deref(Var("p")))],
    )
    consume_guard = Function(
        "consume_guard",
        [Param("g", "Guard")],
        "i32",
        [Return(Binary("add", Field(Var("g"), "value"), IntLit(1)))],
    )
    prologue = _common_prologue(rng)
    return_env = _prologue_env(prologue)
    return_add = _checked_binary(
        "add", Var("borrowed"), IntLit(1), return_env, "ownership.return"
    )
    return_env["return_add"] = _bounded_i32(return_add, return_env, "ownership.return")
    return_expr = _checked_binary(
        "rem", return_add, IntLit(101), return_env, "ownership.return_mod"
    )
    body = list(prologue)
    body.extend(
        [
            Let(
                "a",
                "i32",
                False,
                Call("bump", [Borrow("mutable", Deref(Var("r")))]),
            ),
            Let("q", "&mut i32", False, Borrow("mutable", Deref(Var("r")))),
            Let("b", "i32", False, Call("bump", [Var("q")])),
            Let("c", "i32", False, Call("bump", [Var("r")])),
            Block(
                [
                    Let("dead_a", "i32", False, IntLit(dead_seed)),
                    Let(
                        "dead_b",
                        "i32",
                        False,
                        _checked_binary(
                            "add",
                            Var("dead_a"),
                            IntLit(4),
                            {"dead_a": IntRange(dead_seed, dead_seed)},
                            "ownership.dead_b",
                        ),
                    ),
                ]
            ),
            Block(
                [
                    Let("s", "&i32", False, Borrow("shared", Var("slot"))),
                    Let("shared_val", "i32", False, Call("read_val", [Var("s")])),
                    Let(
                        "g",
                        None,
                        False,
                        StructLit(
                            "Guard",
                            [("value", Binary("add", Var("shared_val"), IntLit(1)))],
                        ),
                    ),
                    Let("gv", "i32", False, Field(Var("g"), "value")),
                    Let("consumed", "i32", False, Call("consume_guard", [Var("g")])),
                    Let("live", None, False, StructLit("Guard", [("value", Var("consumed"))])),
                    Let("lv", "i32", False, Field(Var("live"), "value")),
                    If(
                        Binary("ge", Var("lv"), IntLit(0)),
                        [
                            Return(
                                _mod101(
                                    Binary(
                                        "add",
                                        Binary(
                                            "add",
                                            Binary(
                                                "add",
                                                Binary("add", Var("a"), Var("b")),
                                                Var("c"),
                                            ),
                                            Var("lv"),
                                        ),
                                        Var("borrowed"),
                                    )
                                )
                            )
                        ],
                    ),
                ]
            ),
            Return(return_expr),
        ]
    )
    return _base_program(body, [read_val, consume_guard])


def _build_error_union(seed: int, limited: bool) -> Program:
    rng = _rng(seed, "error-union")
    err_code = rng.randint(1, 9)
    increment = rng.randint(1, 5)
    factor = rng.randint(2, 4)
    add_c = rng.randint(1, 6)
    input_value = rng.randint(2, 9)
    failure = ErrorDecl("Failure", [("code", "i32")])
    step = Function(
        "step",
        [Param("v", "i32")],
        "i32",
        [
            If(
                Binary("lt", Var("v"), IntLit(0)),
                [Return(ErrorLit("Failure", [("code", IntLit(err_code))]))],
            ),
            Return(Binary("add", Var("v"), IntLit(increment))),
        ],
        raises="Failure",
    )
    middle = Function(
        "middle",
        [Param("v", "i32")],
        "i32",
        [
            Let(
                "a",
                None,
                False,
                Propagate(Call("step", [Var("v")])),
            ),
            Return(Binary("mul", Var("a"), IntLit(factor))),
        ],
        raises="Failure",
    )
    top = Function(
        "top",
        [Param("v", "i32")],
        "i32",
        [
            Let(
                "b",
                None,
                False,
                Propagate(Call("middle", [Var("v")])),
            ),
            Return(Binary("add", Var("b"), IntLit(add_c))),
        ],
        raises="Failure",
    )
    body = _common_prologue(rng)
    body.extend(
        [
            Let(
                "raw",
                "i32",
                False,
                ForceUnwrap(Call("top", [IntLit(input_value)])),
            ),
            Let(
                "summed",
                "i32",
                False,
                Binary("add", Binary("add", Var("raw"), Var("borrowed")), IntLit(1)),
            ),
            Let("total", "i32", False, _mod101(Var("summed"))),
            Return(Var("total")),
        ]
    )
    program = Program(
        structs=[_guard_seed_decl()],
        errors=[failure],
        functions=[
            _bump_function(),
            step,
            middle,
            top,
            Function("entry", [], "i32", body),
        ],
    )
    return program


def _build_panic(seed: int, limited: bool) -> Program:
    rng = _rng(seed, "panic-unwrap")
    err_code = rng.randint(1, 9)
    fail_input = -rng.randint(1, 9)
    failure = ErrorDecl("Failure", [("code", "i32")])
    fail_fn = Function(
        "fail",
        [Param("v", "i32")],
        "i32",
        [
            If(
                Binary("lt", Var("v"), IntLit(0)),
                [Return(ErrorLit("Failure", [("code", IntLit(err_code))]))],
            ),
            Return(Var("v")),
        ],
        raises="Failure",
    )
    body = _common_prologue(rng)
    body.extend(
        [
            Let(
                "raw",
                "i32",
                False,
                ForceUnwrap(Call("fail", [IntLit(fail_input)])),
            ),
            Return(Binary("add", Var("raw"), Var("borrowed"))),
        ]
    )
    program = Program(
        structs=[_guard_seed_decl()],
        errors=[failure],
        functions=[_bump_function(), fail_fn, Function("entry", [], "i32", body)],
    )
    return program


_BUILDERS = {
    "arithmetic": _build_arithmetic,
    "bitwise-shifts": _build_bitwise,
    "comparisons-branches": _build_comparisons,
    "loops-control": _build_loops,
    "aggregates": _build_aggregates,
    "enums-match": _build_enums,
    "calls-recursion": _build_calls,
    "ownership-move-deinit": _build_ownership,
    "error-union": _build_error_union,
    "panic-unwrap": _build_panic,
}


def generate_program(seed: int, profile: str, limited: bool = False) -> Program:
    if profile not in _BUILDERS:
        raise ValueError(f"unknown generator profile: {profile}")
    if not isinstance(seed, int) or isinstance(seed, bool) or seed <= 0:
        raise ValueError("seed must be a positive integer")
    program = _BUILDERS[profile](seed, limited)
    validate_program(program)
    return program


def generate_source(seed: int, profile: str, limited: bool = False) -> str:
    source = render_program(generate_program(seed, profile, limited))
    check_ascii(source)
    return source


def line_count(source: str) -> int:
    return len(source.splitlines())


def function_count(source: str) -> int:
    count = 0
    for line in source.splitlines():
        stripped = line.strip()
        if stripped.startswith("fn "):
            count += 1
        count += stripped.count("deinit()")
    return count
