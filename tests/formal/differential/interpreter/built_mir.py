"""Independent Built MIR binary decoder for the Layer 3b reference model.

The framing follows compiler/mir/mir-encoding.cc and built-mir.h directly:

* all multi-byte integers are big-endian;
* byte strings and sequences are prefixed with an unsigned 64-bit length;
* the hex dump emitted by ``zomc compile --emit=mir`` carries one framed
  function record per line;
* nested canonical constant streams are decoded to their closed tags.

The display oriented tests/tools/decode-built-mir.py script is intentionally
not used as a schema API.  This decoder rejects truncated records, unknown
tags, unknown enum values, invalid optional markers, invalid source keys, and
trailing bytes.
"""

from __future__ import annotations

from dataclasses import dataclass, field
import hashlib
from pathlib import Path
import re
from typing import Any, Optional

from . import type_keys as sem_types
from .type_keys import TypeDecodeError, TypeInfo

MAX_SEQUENCE = 1 << 20
MAX_HEX_LINE = 64 * 1024 * 1024


class DecodeError(ValueError):
    """Raised for malformed, truncated, or non-canonical Built MIR bytes."""


@dataclass
class Span:
    file_key: bytes
    filename: str
    start: int
    end: int


@dataclass
class ConstValue:
    tag: str
    value: Any
    offset: int
    end: int
    magnitude_offset: Optional[int] = None
    magnitude_len: Optional[int] = None
    sign: Optional[int] = None
    children: list["ConstValue"] = field(default_factory=list)
    fields: list[tuple[bytes, "ConstValue"]] = field(default_factory=list)
    definition: Optional[bytes] = None


@dataclass
class Projection:
    kind: str
    input_type: TypeInfo
    result_type: TypeInfo
    tag_offset: int
    field_key: Optional[bytes] = None
    index_local: Optional[int] = None
    variant_key: Optional[bytes] = None
    first: Optional[int] = None
    past_last: Optional[int] = None
    index: Optional[int] = None
    variant_present: bool = False
    index_offset: Optional[int] = None
    variant_offset: Optional[int] = None
    offset: int = 0


@dataclass
class Place:
    root_type: TypeInfo
    result_type: TypeInfo
    local: int
    projections: list[Projection]
    offset: int


@dataclass
class Operand:
    kind: str
    offset: int
    place: Optional[Place] = None
    constant_type: Optional[TypeInfo] = None
    constant: Optional[ConstValue] = None


@dataclass
class Rvalue:
    kind: str
    offset: int
    tag_offset: int
    operand: Optional[Operand] = None
    definition: Optional[bytes] = None
    type: Optional[TypeInfo] = None
    elements: list[Any] = field(default_factory=list)
    op: Optional[str] = None
    op_code: Optional[int] = None
    op_offset: Optional[int] = None
    left: Optional[Operand] = None
    right: Optional[Operand] = None
    result_type: Optional[TypeInfo] = None
    source: Optional[Operand] = None
    source_type: Optional[TypeInfo] = None
    target_type: Optional[TypeInfo] = None
    coercion_site: Optional[str] = None
    error_tag: Optional[int] = None
    union_type: Optional[TypeInfo] = None
    success_type: Optional[TypeInfo] = None
    residual_type: Optional[TypeInfo] = None
    payload: Optional[Operand] = None
    field_index: Optional[int] = None
    field_index_offset: Optional[int] = None
    place: Optional[Place] = None
    function_definition: Optional[bytes] = None
    modes: list[str] = field(default_factory=list)
    capture_target: Optional[bytes] = None
    closure_definition: Optional[bytes] = None
    cast_kind: Optional[int] = None
    cast_kind_offset: Optional[int] = None
    projections: list[Projection] = field(default_factory=list)


@dataclass
class Statement:
    kind: str
    offset: int
    tag_offset: int
    destination: Optional[Place] = None
    rvalue: Optional[Rvalue] = None
    initialization: Optional[str] = None
    initialization_offset: Optional[int] = None
    local: Optional[int] = None
    local_offset: Optional[int] = None
    borrow_kind: Optional[str] = None
    borrow_kind_offset: Optional[int] = None
    source: Optional[Place] = None
    variant: Optional[bytes] = None
    unsafe_kind: Optional[str] = None
    scope: Optional[int] = None


@dataclass
class Callee:
    kind: str
    definition: Optional[bytes] = None
    symbol: Optional[str] = None
    instance_definition: Optional[bytes] = None
    substitution: Optional[bytes] = None
    witnesses: Optional[bytes] = None
    offset: int = 0


@dataclass
class SwitchArm:
    value: ConstValue
    target: int
    target_offset: int


@dataclass
class Terminator:
    kind: str
    offset: int
    tag_offset: int
    present: bool = False
    value: Optional[Operand] = None
    unreachable_kind: Optional[str] = None
    unreachable_kind_offset: Optional[int] = None
    span: Optional[Span] = None
    callee: Optional[Callee] = None
    destination: Optional[Place] = None
    effect: Optional[str] = None
    effect_offset: Optional[int] = None
    effect_local: Optional[int] = None
    arguments: list[Operand] = field(default_factory=list)
    normal_target: Optional[int] = None
    normal_target_offset: Optional[int] = None
    unwind_target: Optional[int] = None
    unwind_present_offset: Optional[int] = None
    target: Optional[int] = None
    target_offset: Optional[int] = None
    discriminant: Optional[Operand] = None
    arms: list[SwitchArm] = field(default_factory=list)
    default_target: Optional[int] = None
    default_target_offset: Optional[int] = None
    interface_key: Optional[bytes] = None
    method_key: Optional[bytes] = None
    function: Optional[Operand] = None
    entry_callee: Optional[Callee] = None
    argument: Optional[Operand] = None
    handle: Optional[Operand] = None


@dataclass
class Block:
    id: int
    source_scope: int
    statements: list[Statement]
    terminator: Terminator
    offset: int
    id_offset: int


@dataclass
class SourceScope:
    id: int
    parent: Optional[int]
    span: Span


@dataclass
class Local:
    id: int
    kind: str
    type: TypeInfo
    source_scope: int
    span: Span


LOCAL_KINDS = (
    "temporary",
    "result",
    "local",
    "parameter",
)
CAPTURE_MODES = ("shared", "mutable", "move", "copy")
COMPARISONS = ("eq", "ne", "lt", "le", "gt", "ge")
ARITHMETIC = (
    "add",
    "sub",
    "mul",
    "div",
    "rem",
    "pow",
    "shl",
    "shr",
    "ushr",
    "and",
    "or",
    "xor",
)
COERCION_SITES = (
    "annotated-initializer",
    "argument",
    "return",
    "aggregate-field",
    "assignment-rhs",
    "conditional-then",
    "conditional-else",
    "explicit-dyn-annotation",
)
DEFINITION_KINDS = {
    0x01: "module-alias",
    0x02: "function",
    0x03: "method",
    0x04: "constructor",
    0x05: "destructor",
    0x06: "class",
    0x07: "struct",
    0x08: "interface",
    0x09: "enum",
    0x0A: "error",
    0x0B: "type-alias",
    0x0C: "associated-type",
    0x0D: "field",
    0x0E: "enum-variant",
    0x0F: "parameter",
    0x10: "type-parameter",
    0x11: "constant",
    0x12: "static",
    0x13: "local",
    0x14: "pattern-binding",
    0x15: "closure",
}
FUNCTION_KINDS = {0x01: "function"}
STATEMENT_KINDS = {
    0x01: "assign",
    0x02: "storage-live",
    0x03: "storage-dead",
    0x04: "borrow",
    0x05: "set-discriminant",
    0x06: "deinitialize",
    0x07: "unsafe-boundary",
}
RVALUE_KINDS = {
    0x01: "use",
    0x02: "nominal-aggregate",
    0x03: "comparison",
    0x04: "arithmetic",
    0x05: "erase",
    0x06: "error-union",
    0x07: "extract-field",
    0x08: "function-address",
    0x09: "discriminant",
    0x0A: "tuple-aggregate",
    0x0B: "array-aggregate",
    0x0C: "closure-environment",
    0x0D: "take-closure-environment",
    0x0E: "pointer-cast",
    0x0F: "global-load",
    0x10: "global-addr",
}
TERMINATOR_KINDS = {
    0x01: "return",
    0x02: "unreachable",
    0x03: "call",
    0x04: "goto",
    0x05: "switch",
    0x06: "indirect-call",
    0x07: "code-pointer-call",
    0x08: "task-spawn",
    0x09: "task-join",
}


class _Cursor:
    def __init__(self, data: bytes):
        self.data = data
        self.pos = 0

    def take(self, size: int) -> bytes:
        if size < 0 or self.pos + size > len(self.data):
            raise DecodeError("truncated Built MIR record")
        result = self.data[self.pos : self.pos + size]
        self.pos += size
        return result

    def u8(self) -> int:
        return self.take(1)[0]

    def u32(self) -> int:
        return int.from_bytes(self.take(4), "big")

    def u64(self) -> int:
        return int.from_bytes(self.take(8), "big")

    def count(self) -> int:
        value = self.u64()
        if value > MAX_SEQUENCE:
            raise DecodeError("Built MIR sequence is too large")
        return value

    def frame(self) -> tuple[bytes, int]:
        offset = self.pos
        size = self.u64()
        if size > MAX_SEQUENCE:
            raise DecodeError("Built MIR frame is too large")
        return self.take(size), offset

    def byte_string(self) -> bytes:
        return self.frame()[0]

    def name(self, values: tuple[str, ...]) -> str:
        tag = self.u8()
        if not 1 <= tag <= len(values):
            raise DecodeError(f"unknown tag {tag}")
        return values[tag - 1]

    def present(self) -> bool:
        tag = self.u8()
        if tag > 1:
            raise DecodeError(f"invalid optional tag {tag}")
        return bool(tag)

    def done(self) -> None:
        if self.pos != len(self.data):
            raise DecodeError("trailing bytes in Built MIR record")


def _parse_scalar(cur: _Cursor) -> str:
    raw = cur.byte_string()
    if len(raw) > (1 << 16):
        raise DecodeError("canonical scalar is too large")
    try:
        return raw.decode("utf-8")
    except UnicodeDecodeError as error:
        raise DecodeError("canonical scalar is not valid UTF-8") from error


def _parse_relative_path(cur: _Cursor) -> list[str]:
    count = cur.count()
    return [_parse_scalar(cur) for _ in range(count)]


def _parse_workspace_relative_path(cur: _Cursor) -> list[str]:
    parent_count = cur.u32()
    if parent_count > 64:
        raise DecodeError("workspace relative path has too many leading parents")
    return _parse_relative_path(cur)


def _parse_package_key(cur: _Cursor) -> None:
    source_kind = cur.u8()
    if source_kind == 1:
        _parse_scalar(cur)
        cur.take(32)
    elif source_kind == 2:
        _parse_scalar(cur)
        algorithm = cur.u8()
        if algorithm == 1:
            cur.take(20)
        elif algorithm == 2:
            cur.take(32)
        else:
            raise DecodeError("unknown VCS revision algorithm")
        _parse_relative_path(cur)
    elif source_kind == 3:
        _parse_workspace_relative_path(cur)
    else:
        raise DecodeError(f"unknown package source kind {source_kind}")
    _parse_scalar(cur)
    _parse_scalar(cur)
    features = cur.count()
    for _ in range(features):
        _parse_scalar(cur)


def _parse_source_file_key(cur: _Cursor) -> tuple[bytes, str]:
    start = cur.pos
    unit_kind = cur.u8()
    if unit_kind == 1:
        _parse_package_key(cur)
    elif unit_kind == 2:
        component = cur.u8()
        if not 1 <= component <= 16:
            raise DecodeError(f"unknown toolchain component {component}")
    else:
        raise DecodeError(f"unknown compilation unit kind {unit_kind}")
    crate_kind = cur.u8()
    if not 1 <= crate_kind <= 6:
        raise DecodeError(f"unknown crate target kind {crate_kind}")
    _parse_scalar(cur)
    domain = cur.u8()
    if domain not in (1, 2):
        raise DecodeError(f"unknown compilation domain {domain}")
    for _ in range(5):
        _parse_scalar(cur)
    pointer_width = cur.u32()
    if pointer_width == 0 or pointer_width > 1024:
        raise DecodeError("invalid target pointer width")
    endianness = cur.u8()
    if endianness not in (1, 2):
        raise DecodeError(f"unknown target endianness {endianness}")
    features = cur.count()
    for _ in range(features):
        _parse_scalar(cur)
    cur.u32()
    for _ in range(3):
        value = cur.u8()
        if value > 1:
            raise DecodeError("invalid semantic compiler option boolean")
    if cur.present():
        cur.take(32)
    origin_kind = cur.u8()
    segments: list[str]
    if origin_kind == 1:
        segments = _parse_workspace_relative_path(cur)
    elif origin_kind in (2, 3):
        _parse_package_key(cur)
        segments = _parse_relative_path(cur)
    elif origin_kind == 4:
        cur.take(32)
        segments = _parse_relative_path(cur)
    elif origin_kind == 5:
        component = cur.u8()
        if not 1 <= component <= 16:
            raise DecodeError(f"unknown toolchain component {component}")
        segments = _parse_relative_path(cur)
    else:
        raise DecodeError(f"unknown source origin kind {origin_kind}")
    raw = cur.data[start : cur.pos]
    filename = segments[-1] if segments else ""
    return raw, filename


def _parse_span(cur: _Cursor, expected_key: bytes) -> Span:
    raw_key, filename = _parse_source_file_key(cur)
    if expected_key and raw_key != expected_key:
        raise DecodeError("inconsistent Built MIR source key")
    start = cur.u64()
    end = cur.u64()
    if start > end:
        raise DecodeError("invalid Built MIR source span")
    return Span(file_key=raw_key, filename=filename, start=start, end=end)


def _parse_const_value(cur: _Cursor) -> ConstValue:
    offset = cur.pos
    tag_code = cur.u8()
    if not 1 <= tag_code <= 11:
        raise DecodeError(f"unknown constant tag {tag_code}")
    if tag_code == 1:
        sign = cur.u8()
        if sign not in (1, 2):
            raise DecodeError(f"invalid integer sign tag {sign}")
        magnitude_frame, frame_offset = cur.frame()
        if sign == 2 and not magnitude_frame:
            raise DecodeError("negative constant has empty magnitude")
        if magnitude_frame and magnitude_frame[0] == 0:
            raise DecodeError("constant magnitude has a leading zero byte")
        magnitude = int.from_bytes(magnitude_frame, "big")
        value = -magnitude if sign == 2 else magnitude
        return ConstValue(
            tag="integer",
            value=value,
            offset=offset,
            end=cur.pos,
            magnitude_offset=frame_offset + 8,
            magnitude_len=len(magnitude_frame),
            sign=sign,
        )
    if tag_code == 2:
        width = cur.u8()
        if width == 1:
            bits = int.from_bytes(cur.take(4), "big")
            return ConstValue(tag="float", value=bits, offset=offset, end=cur.pos)
        if width == 2:
            bits = int.from_bytes(cur.take(8), "big")
            return ConstValue(tag="float", value=bits, offset=offset, end=cur.pos)
        raise DecodeError(f"invalid float width tag {width}")
    if tag_code == 3:
        present = cur.present()
        return ConstValue(tag="bool", value=present, offset=offset, end=cur.pos)
    if tag_code == 4:
        scalar = cur.u32()
        return ConstValue(tag="char", value=scalar, offset=offset, end=cur.pos)
    if tag_code == 5:
        raw = cur.byte_string()
        return ConstValue(tag="string", value=raw, offset=offset, end=cur.pos)
    if tag_code == 6:
        return ConstValue(tag="null", value=None, offset=offset, end=cur.pos)
    if tag_code == 7:
        return ConstValue(tag="unit", value=None, offset=offset, end=cur.pos)
    if tag_code in (8, 9):
        count = cur.count()
        children = [_parse_const_value(cur) for _ in range(count)]
        kind = "tuple" if tag_code == 8 else "array"
        return ConstValue(
            tag=kind,
            value=None,
            offset=offset,
            end=cur.pos,
            children=children,
        )
    if tag_code == 10:
        count = cur.count()
        fields = []
        for _ in range(count):
            name = cur.byte_string()
            value = _parse_const_value(cur)
            fields.append((name, value))
        return ConstValue(
            tag="object",
            value=None,
            offset=offset,
            end=cur.pos,
            fields=fields,
        )
    definition = cur.take(32)
    count = cur.count()
    children = [_parse_const_value(cur) for _ in range(count)]
    return ConstValue(
        tag="enum",
        value=None,
        offset=offset,
        end=cur.pos,
        children=children,
        definition=definition,
    )


def _parse_const_frame(cur: _Cursor, types: dict[bytes, TypeInfo]) -> ConstValue:
    raw, frame_offset = cur.frame()
    inner = _Cursor(raw)
    value = _parse_const_value(inner)
    inner.done()
    # Convert inner offsets to absolute record offsets.
    _shift_const_offsets(value, frame_offset + 8)
    return value


def _shift_const_offsets(value: ConstValue, delta: int) -> None:
    value.offset += delta
    value.end += delta
    if value.magnitude_offset is not None:
        value.magnitude_offset += delta
    for child in value.children:
        _shift_const_offsets(child, delta)
    for _, child in value.fields:
        _shift_const_offsets(child, delta)


def _parse_type_frame(cur: _Cursor, types: dict[bytes, TypeInfo]) -> TypeInfo:
    raw = cur.byte_string()
    try:
        info = sem_types.decode_type_key(raw)
    except TypeDecodeError as error:
        raise DecodeError(str(error)) from error
    types.setdefault(info.digest, info)
    return info


def _parse_projection(cur: _Cursor, types: dict[bytes, TypeInfo]) -> Projection:
    proj_offset = cur.pos
    tag_offset = cur.pos
    tag = cur.u8()
    input_type = _parse_type_frame(cur, types)
    proj_result_type = _parse_type_frame(cur, types)
    projection = Projection(
        kind="",
        input_type=input_type,
        result_type=proj_result_type,
        tag_offset=tag_offset,
        offset=proj_offset,
    )
    if tag == 1:
        projection.kind = "field"
        projection.field_key = cur.byte_string()
        if len(projection.field_key) != 32:
            raise DecodeError("field projection key is not 32 bytes")
    elif tag == 2:
        projection.kind = "index"
        projection.index_offset = cur.pos
        projection.index_local = cur.u32()
        if projection.index_local == 0:
            raise DecodeError("index projection local must be nonzero")
    elif tag == 3:
        projection.kind = "dereference"
    elif tag == 4:
        projection.kind = "downcast"
        projection.variant_key = cur.byte_string()
        if len(projection.variant_key) != 32:
            raise DecodeError("downcast variant key is not 32 bytes")
    elif tag == 5:
        projection.kind = "subslice"
        projection.index_offset = cur.pos
        projection.first = cur.u32()
        projection.past_last = cur.u32()
        if projection.first > projection.past_last:
            raise DecodeError("invalid subslice projection bounds")
    elif tag == 6:
        projection.kind = "positional-field"
        projection.index_offset = cur.pos
        projection.index = cur.u32()
        projection.variant_present = cur.present()
        if projection.variant_present:
            projection.variant_offset = cur.pos
            projection.variant_key = cur.byte_string()
            if len(projection.variant_key) != 32:
                raise DecodeError("positional field variant key is not 32 bytes")
    else:
        raise DecodeError(f"unknown projection tag {tag}")
    return projection


def _parse_place(cur: _Cursor, types: dict[bytes, TypeInfo]) -> Place:
    offset = cur.pos
    root_type = _parse_type_frame(cur, types)
    result_type = _parse_type_frame(cur, types)
    local = cur.u32()
    if local == 0:
        raise DecodeError("place local ordinal must be nonzero")
    projections = [_parse_projection(cur, types) for _ in range(cur.count())]
    return Place(
        root_type=root_type,
        result_type=result_type,
        local=local,
        projections=projections,
        offset=offset,
    )


def _parse_operand(cur: _Cursor, types: dict[bytes, TypeInfo]) -> Operand:
    offset = cur.pos
    kind = cur.name(("copy", "move", "const"))
    if kind in ("copy", "move"):
        return Operand(kind=kind, offset=offset, place=_parse_place(cur, types))
    constant_type = _parse_type_frame(cur, types)
    constant = _parse_const_frame(cur, types)
    return Operand(
        kind="const",
        offset=offset,
        constant_type=constant_type,
        constant=constant,
    )


def _parse_definition_key_frame(cur: _Cursor) -> bytes:
    key = cur.byte_string()
    if len(key) != 32:
        raise DecodeError("definition key is not 32 bytes")
    return key


def _parse_rvalue(cur: _Cursor, types: dict[bytes, TypeInfo]) -> Rvalue:
    offset = cur.pos
    tag_offset = cur.pos
    tag = cur.u8()
    if tag not in RVALUE_KINDS:
        raise DecodeError(f"unknown rvalue tag {tag}")
    kind = RVALUE_KINDS[tag]
    value = Rvalue(kind=kind, offset=offset, tag_offset=tag_offset)
    if kind == "use":
        value.operand = _parse_operand(cur, types)
    elif kind == "nominal-aggregate":
        value.definition = _parse_definition_key_frame(cur)
        value.type = _parse_type_frame(cur, types)
        elements = []
        for _ in range(cur.count()):
            field_key = _parse_definition_key_frame(cur)
            operand = _parse_operand(cur, types)
            elements.append((field_key, operand))
        value.elements = elements
    elif kind in ("comparison", "arithmetic"):
        value.op_offset = cur.pos
        op_code = cur.u8()
        ops = COMPARISONS if kind == "comparison" else ARITHMETIC
        if not 1 <= op_code <= len(ops):
            raise DecodeError(f"unknown {kind} operator tag {op_code}")
        value.op_code = op_code
        value.op = ops[op_code - 1]
        value.left = _parse_operand(cur, types)
        value.right = _parse_operand(cur, types)
        value.result_type = _parse_type_frame(cur, types)
    elif kind == "erase":
        value.source = _parse_operand(cur, types)
        value.source_type = _parse_type_frame(cur, types)
        value.target_type = _parse_type_frame(cur, types)
        if cur.present():
            value.coercion_site = cur.name(COERCION_SITES)
    elif kind == "error-union":
        error_tag = cur.u8()
        if error_tag > 1:
            raise DecodeError(f"unknown error-union tag {error_tag}")
        value.error_tag = error_tag
        value.union_type = _parse_type_frame(cur, types)
        value.success_type = _parse_type_frame(cur, types)
        value.residual_type = _parse_type_frame(cur, types)
        value.payload = _parse_operand(cur, types)
    elif kind == "extract-field":
        value.field_index_offset = cur.pos
        value.field_index = cur.u32()
        value.source = _parse_operand(cur, types)
        value.result_type = _parse_type_frame(cur, types)
    elif kind == "function-address":
        value.function_definition = _parse_definition_key_frame(cur)
        value.result_type = _parse_type_frame(cur, types)
    elif kind == "discriminant":
        value.place = _parse_place(cur, types)
        value.result_type = _parse_type_frame(cur, types)
    elif kind in ("tuple-aggregate", "array-aggregate"):
        value.type = _parse_type_frame(cur, types)
        value.elements = [_parse_operand(cur, types) for _ in range(cur.count())]
    elif kind == "closure-environment":
        value.closure_definition = _parse_definition_key_frame(cur)
        value.type = _parse_type_frame(cur, types)
        elements = []
        modes = []
        for _ in range(cur.count()):
            modes.append(cur.name(CAPTURE_MODES))
            elements.append(_parse_operand(cur, types))
        value.elements = elements
        value.modes = modes
    elif kind == "take-closure-environment":
        value.place = _parse_place(cur, types)
        value.result_type = _parse_type_frame(cur, types)
    elif kind == "pointer-cast":
        value.source = _parse_operand(cur, types)
        value.source_type = _parse_type_frame(cur, types)
        value.target_type = _parse_type_frame(cur, types)
        value.cast_kind_offset = cur.pos
        cast_kind = cur.u8()
        if not 1 <= cast_kind <= 0x0F:
            raise DecodeError(f"unknown pointer cast kind {cast_kind}")
        value.cast_kind = cast_kind
    elif kind == "global-load":
        value.function_definition = _parse_definition_key_frame(cur)
        value.result_type = _parse_type_frame(cur, types)
    elif kind == "global-addr":
        value.function_definition = _parse_definition_key_frame(cur)
        value.result_type = _parse_type_frame(cur, types)
        value.projections = [_parse_projection(cur, types) for _ in range(cur.count())]
    else:
        raise DecodeError(f"unhandled rvalue kind {kind}")
    return value


def _parse_statement(cur: _Cursor, types: dict[bytes, TypeInfo]) -> Statement:
    offset = cur.pos
    tag_offset = cur.pos
    tag = cur.u8()
    if tag not in STATEMENT_KINDS:
        raise DecodeError(f"unknown statement tag {tag}")
    kind = STATEMENT_KINDS[tag]
    statement = Statement(kind=kind, offset=offset, tag_offset=tag_offset)
    if kind == "assign":
        statement.destination = _parse_place(cur, types)
        statement.rvalue = _parse_rvalue(cur, types)
        statement.initialization_offset = cur.pos
        statement.initialization = cur.name(("initialize", "overwrite"))
    elif kind in ("storage-live", "storage-dead"):
        statement.local_offset = cur.pos
        statement.local = cur.u32()
        if statement.local == 0:
            raise DecodeError("storage statement local must be nonzero")
    elif kind == "borrow":
        statement.destination = _parse_place(cur, types)
        statement.borrow_kind_offset = cur.pos
        statement.borrow_kind = cur.name(("shared", "mutable"))
        statement.source = _parse_place(cur, types)
    elif kind == "set-discriminant":
        statement.destination = _parse_place(cur, types)
        statement.variant = _parse_definition_key_frame(cur)
    elif kind == "deinitialize":
        statement.destination = _parse_place(cur, types)
    elif kind == "unsafe-boundary":
        statement.unsafe_kind = cur.name(("enter", "exit"))
        statement.local_offset = cur.pos
        statement.scope = cur.u32()
        if statement.scope == 0:
            raise DecodeError("unsafe scope id must be nonzero")
    return statement


def _parse_callee(cur: _Cursor) -> Callee:
    offset = cur.pos
    framed, _ = cur.frame()
    if len(framed) == 32:
        return Callee(kind="source", definition=framed, offset=offset)
    if not framed:
        raise DecodeError("empty callable identity frame")
    inner = _Cursor(framed)
    domain = inner.u8()
    if domain == 0x43:
        definition = _parse_definition_key_frame(inner)
        symbol_raw = inner.byte_string()
        try:
            symbol = symbol_raw.decode("ascii")
        except UnicodeDecodeError as error:
            raise DecodeError("external C symbol is not ASCII") from error
        if not symbol:
            raise DecodeError("external C symbol is empty")
        inner.done()
        return Callee(
            kind="external-cdecl",
            definition=definition,
            symbol=symbol,
            offset=offset,
        )
    if domain == 0x4D:
        definition = inner.byte_string()
        substitution = inner.byte_string()
        witnesses = inner.byte_string()
        inner.done()
        if len(definition) != 32:
            raise DecodeError("instance definition key is not 32 bytes")
        return Callee(
            kind="instance",
            instance_definition=definition,
            substitution=substitution,
            witnesses=witnesses,
            offset=offset,
        )
    raise DecodeError(f"unknown callable identity domain {domain}")


def _parse_optional_local(cur: _Cursor, effect: str) -> int:
    if effect in ("activate-mutable-receiver", "consume-closure-environment"):
        local = cur.u32()
        if local == 0:
            raise DecodeError("call effect local must be nonzero")
        return local
    return 0


def _parse_terminator(cur: _Cursor, types: dict[bytes, TypeInfo]) -> Terminator:
    offset = cur.pos
    tag_offset = cur.pos
    tag = cur.u8()
    if tag not in TERMINATOR_KINDS:
        raise DecodeError(f"unknown terminator tag {tag}")
    kind = TERMINATOR_KINDS[tag]
    terminator = Terminator(kind=kind, offset=offset, tag_offset=tag_offset)
    if kind == "return":
        if cur.present():
            terminator.present = True
            terminator.value = _parse_operand(cur, types)
    elif kind == "unreachable":
        terminator.unreachable_kind_offset = cur.pos
        terminator.unreachable_kind = cur.name(("plain", "forced-unwrap"))
        if terminator.unreachable_kind == "forced-unwrap":
            terminator.span = _parse_span(cur, b"")
            if not terminator.span.file_key:
                raise DecodeError("forced-unwrap panic lacks a source key")
    elif kind == "call":
        terminator.callee = _parse_callee(cur)
        terminator.destination = _parse_place(cur, types)
        # Parse fields directly to capture target offsets.
        terminator.effect_offset = cur.pos
        terminator.effect = cur.name(
            ("ordinary", "activate-mutable-receiver", "consume-closure-environment")
        )
        terminator.effect_local = _parse_optional_local(cur, terminator.effect)
        terminator.arguments = [_parse_operand(cur, types) for _ in range(cur.count())]
        terminator.normal_target_offset = cur.pos
        terminator.normal_target = cur.u32()
        terminator.unwind_present_offset = cur.pos
        if cur.present():
            terminator.unwind_target = cur.u32()
    elif kind == "goto":
        terminator.target_offset = cur.pos
        terminator.target = cur.u32()
        if terminator.target == 0:
            raise DecodeError("goto target must be nonzero")
    elif kind == "switch":
        terminator.discriminant = _parse_operand(cur, types)
        arms = []
        for _ in range(cur.count()):
            constant = _parse_const_frame(cur, types)
            target_offset = cur.pos
            target = cur.u32()
            if target == 0:
                raise DecodeError("switch arm target must be nonzero")
            arms.append(SwitchArm(value=constant, target=target, target_offset=target_offset))
        terminator.arms = arms
        terminator.default_target_offset = cur.pos
        terminator.default_target = cur.u32()
        if terminator.default_target == 0:
            raise DecodeError("switch default target must be nonzero")
    elif kind == "indirect-call":
        terminator.interface_key = _parse_definition_key_frame(cur)
        terminator.method_key = _parse_definition_key_frame(cur)
        terminator.value = _parse_operand(cur, types)
        terminator.destination = _parse_place(cur, types)
        terminator.effect_offset = cur.pos
        terminator.effect = cur.name(
            ("ordinary", "activate-mutable-receiver", "consume-closure-environment")
        )
        terminator.effect_local = _parse_optional_local(cur, terminator.effect)
        terminator.arguments = [_parse_operand(cur, types) for _ in range(cur.count())]
        terminator.normal_target_offset = cur.pos
        terminator.normal_target = cur.u32()
        terminator.unwind_present_offset = cur.pos
        if cur.present():
            terminator.unwind_target = cur.u32()
    elif kind == "code-pointer-call":
        terminator.function = _parse_operand(cur, types)
        terminator.destination = _parse_place(cur, types)
        terminator.effect_offset = cur.pos
        terminator.effect = cur.name(
            ("ordinary", "activate-mutable-receiver", "consume-closure-environment")
        )
        terminator.effect_local = _parse_optional_local(cur, terminator.effect)
        terminator.arguments = [_parse_operand(cur, types) for _ in range(cur.count())]
        terminator.normal_target_offset = cur.pos
        terminator.normal_target = cur.u32()
        terminator.unwind_present_offset = cur.pos
        if cur.present():
            terminator.unwind_target = cur.u32()
    elif kind == "task-spawn":
        terminator.entry_callee = _parse_callee(cur)
        terminator.argument = _parse_operand(cur, types)
        terminator.destination = _parse_place(cur, types)
        terminator.normal_target_offset = cur.pos
        terminator.normal_target = cur.u32()
        if terminator.normal_target == 0:
            raise DecodeError("task-spawn target must be nonzero")
    elif kind == "task-join":
        terminator.handle = _parse_operand(cur, types)
        terminator.destination = _parse_place(cur, types)
        terminator.normal_target_offset = cur.pos
        terminator.normal_target = cur.u32()
        if terminator.normal_target == 0:
            raise DecodeError("task-join target must be nonzero")
    return terminator


def decode_function_record(data: bytes, types: Optional[dict[bytes, TypeInfo]] = None) -> Function:
    """Decode one framed Built MIR function record strictly."""

    if types is None:
        types = {}
    cur = _Cursor(data)
    owner_key = cur.byte_string()
    if len(owner_key) != 32:
        raise DecodeError("function owner key is not 32 bytes")
    kind_offset = cur.pos
    kind_code = cur.u8()
    if kind_code not in FUNCTION_KINDS:
        raise DecodeError(f"unknown MIR function kind {kind_code}")
    source_kind_code = cur.u8()
    if source_kind_code not in DEFINITION_KINDS:
        raise DecodeError(f"unknown definition kind {source_kind_code}")
    result_type = _parse_type_frame(cur, types)
    source_key_raw, source_filename = _parse_source_file_key(cur)
    span_start = cur.u64()
    span_end = cur.u64()
    if span_start > span_end:
        raise DecodeError("invalid function source span")
    source_span = Span(source_key_raw, source_filename, span_start, span_end)

    scopes: list[SourceScope] = []
    for _ in range(cur.count()):
        scope_id = cur.u32()
        if scope_id == 0:
            raise DecodeError("source scope id must be nonzero")
        parent = None
        if cur.present():
            parent = cur.u32()
            if parent == 0:
                raise DecodeError("source scope parent must be nonzero")
        span = _parse_span(cur, source_key_raw)
        scopes.append(SourceScope(scope_id, parent, span))

    locals_list: list[Local] = []
    for _ in range(cur.count()):
        local_id = cur.u32()
        if local_id == 0:
            raise DecodeError("local id must be nonzero")
        local_kind = cur.name(LOCAL_KINDS)
        local_type = _parse_type_frame(cur, types)
        scope_ref = cur.u32()
        span = _parse_span(cur, source_key_raw)
        locals_list.append(Local(local_id, local_kind, local_type, scope_ref, span))

    blocks: list[Block] = []
    for _ in range(cur.count()):
        block_offset = cur.pos
        id_offset = cur.pos
        block_id = cur.u32()
        if block_id == 0:
            raise DecodeError("block id must be nonzero")
        source_scope = cur.u32()
        statement_count = cur.count()
        statements = [_parse_statement(cur, types) for _ in range(statement_count)]
        terminator = _parse_terminator(cur, types)
        blocks.append(
            Block(
                id=block_id,
                source_scope=source_scope,
                statements=statements,
                terminator=terminator,
                offset=block_offset,
                id_offset=id_offset,
            )
        )
    cur.done()

    function = Function(
        owner_key=owner_key,
        kind=FUNCTION_KINDS[kind_code],
        kind_code=kind_code,
        kind_offset=kind_offset,
        source_definition_kind=DEFINITION_KINDS[source_kind_code],
        source_definition_kind_code=source_kind_code,
        result_type=result_type,
        source_span=source_span,
        source_scopes=scopes,
        locals=locals_list,
        blocks=blocks,
        record_bytes=data,
        record_size=len(data),
    )
    _validate_function_structure(function)
    return function


@dataclass
class Function:
    owner_key: bytes
    kind: str
    kind_code: int
    kind_offset: int
    source_definition_kind: str
    source_definition_kind_code: int
    result_type: TypeInfo
    source_span: Span
    source_scopes: list[SourceScope]
    locals: list[Local]
    blocks: list[Block]
    record_bytes: bytes
    record_size: int
    name: Optional[str] = None
    hex_line_index: Optional[int] = None

    def local_by_id(self, local_id: int) -> Optional[Local]:
        for local in self.locals:
            if local.id == local_id:
                return local
        return None

    def block_by_id(self, block_id: int) -> Optional[Block]:
        for block in self.blocks:
            if block.id == block_id:
                return block
        return None


@dataclass
class GlobalDependency:
    definition: bytes
    digest: bytes


_RUNTIME_OP_KINDS = {
    1: "literal",
    2: "global-load",
    3: "unary",
    4: "binary",
    5: "array-aggregate",
    6: "struct-aggregate",
    7: "enum-variant",
    8: "global-store",
}
_RUNTIME_UNARY_OPS = {1, 2, 3, 4}
_RUNTIME_BINARY_OPS = set(range(0x0C, 0x11)) | set(range(0x12, 0x22))


@dataclass
class RuntimeInitializerNode:
    kind: str
    offset: int
    kind_offset: int
    type: TypeInfo
    constant: Optional[ConstValue] = None
    definition: Optional[bytes] = None
    definition_offset: Optional[int] = None
    operation: Optional[int] = None
    operation_offset: Optional[int] = None
    operand_a: Optional[int] = None
    operand_b: Optional[int] = None
    operands: list[int] = field(default_factory=list)
    fields: list[bytes] = field(default_factory=list)


@dataclass
class GlobalDeclaration:
    definition_key: bytes
    definition_kind: str
    mutability: str
    type: TypeInfo
    constant: Optional[ConstValue]
    dependencies: list[GlobalDependency]
    source_ordinal: int
    linkage: str
    visibility: str
    record_bytes: bytes
    runtime_initialized: bool = False
    runtime_root: Optional[int] = None
    runtime_operations: list[RuntimeInitializerNode] = field(default_factory=list)
    runtime_dependencies: list[bytes] = field(default_factory=list)
    hex_line_index: Optional[int] = None
    mutability_offset: Optional[int] = None
    dependencies_offset: Optional[int] = None
    source_ordinal_offset: Optional[int] = None


def _parse_runtime_initializer_node(
    cur: _Cursor, index: int, types: dict[bytes, TypeInfo]
) -> RuntimeInitializerNode:
    offset = cur.pos
    kind_offset = cur.pos
    tag = cur.u8()
    if tag not in _RUNTIME_OP_KINDS:
        raise DecodeError(f"unknown runtime initializer op tag {tag}")
    node = RuntimeInitializerNode(
        kind=_RUNTIME_OP_KINDS[tag],
        offset=offset,
        kind_offset=kind_offset,
        type=_parse_type_frame(cur, types),
    )
    if node.kind == "literal":
        node.constant = _parse_const_frame(cur, types)
    elif node.kind == "global-load":
        node.definition_offset = cur.pos + 8
        node.definition = _parse_definition_key_frame(cur)
    elif node.kind == "unary":
        node.operation_offset = cur.pos
        node.operation = cur.u8()
        if node.operation not in _RUNTIME_UNARY_OPS:
            raise DecodeError(f"invalid runtime unary operation {node.operation}")
        node.operand_a = cur.u32()
        if node.operand_a >= index:
            raise DecodeError("runtime unary operand does not precede its node")
    elif node.kind == "binary":
        node.operation_offset = cur.pos
        node.operation = cur.u8()
        if node.operation not in _RUNTIME_BINARY_OPS:
            raise DecodeError(f"invalid runtime binary operation {node.operation}")
        node.operand_a = cur.u32()
        node.operand_b = cur.u32()
        if node.operand_a >= index or node.operand_b >= index:
            raise DecodeError("runtime binary operand does not precede its node")
    elif node.kind in ("array-aggregate", "struct-aggregate", "enum-variant"):
        if node.kind in ("struct-aggregate", "enum-variant"):
            node.definition_offset = cur.pos + 8
            node.definition = _parse_definition_key_frame(cur)
        if node.kind == "struct-aggregate":
            field_count = cur.count()
            if field_count == 0:
                raise DecodeError("runtime struct-aggregate has no fields")
            node.fields = [_parse_definition_key_frame(cur) for _ in range(field_count)]
        operand_count = cur.count()
        if operand_count == 0:
            raise DecodeError("runtime aggregate has no operands")
        if node.kind == "struct-aggregate" and operand_count != len(node.fields):
            raise DecodeError("runtime struct-aggregate field and operand counts differ")
        node.operands = [cur.u32() for _ in range(operand_count)]
        if any(operand >= index for operand in node.operands):
            raise DecodeError("runtime aggregate operand does not precede its node")
    elif node.kind == "global-store":
        node.definition_offset = cur.pos + 8
        node.definition = _parse_definition_key_frame(cur)
        node.operand_a = cur.u32()
        if node.operand_a >= index:
            raise DecodeError("runtime global-store operand does not precede its node")
    return node


def decode_global_record(
    data: bytes,
    types: Optional[dict[bytes, TypeInfo]] = None,
    index: Optional[int] = None,
) -> GlobalDeclaration:
    """Decode one framed module global declaration strictly.

    ``index`` is the dense section ordinal assigned by the encoder. When
    provided, the embedded ``source_ordinal`` must match it exactly.
    """

    if types is None:
        types = {}
    cur = _Cursor(data)
    definition_key = _parse_definition_key_frame(cur)
    kind_code = cur.u8()
    if kind_code not in (0x11, 0x12):
        raise DecodeError(f"global definition kind is not constant or static: {kind_code}")
    mutability_offset = cur.pos
    mutability = cur.name(("const", "mutable"))
    type_info = _parse_type_frame(cur, types)
    constant_present = cur.present()
    constant = _parse_const_frame(cur, types) if constant_present else None
    dependencies_offset = cur.pos
    dependency_count = cur.count()
    dependencies = []
    seen_dependencies = set()
    for _ in range(dependency_count):
        dependency_key = _parse_definition_key_frame(cur)
        if dependency_key == definition_key:
            raise DecodeError("module global dependency references itself")
        if dependency_key in seen_dependencies:
            raise DecodeError("duplicate module global dependency key")
        seen_dependencies.add(dependency_key)
        digest = cur.take(32)
        dependencies.append(GlobalDependency(dependency_key, digest))
    source_ordinal_offset = cur.pos
    source_ordinal = cur.u32()
    if index is not None and source_ordinal != index:
        raise DecodeError(
            f"module global source ordinal {source_ordinal} does not match its "
            f"dense section index {index}"
        )
    linkage = cur.name(("internal", "external"))
    visibility = cur.name(("module", "external"))
    if not (
        (linkage == "internal" and visibility == "module")
        or (linkage == "external" and visibility == "external")
    ):
        raise DecodeError("module global linkage and visibility disagree")
    runtime_initialized = cur.present()
    runtime_root: Optional[int] = None
    runtime_operations: list[RuntimeInitializerNode] = []
    runtime_dependencies: list[bytes] = []
    if runtime_initialized:
        if kind_code != 0x12 or mutability != "mutable" or linkage != "internal":
            raise DecodeError("runtime initializer requires an internal mutable static binding")
        runtime_root = cur.u32()
        operation_count = cur.count()
        if operation_count < 2:
            raise DecodeError("runtime initializer has fewer than two operations")
        for operation_index in range(operation_count):
            runtime_operations.append(
                _parse_runtime_initializer_node(cur, operation_index, types)
            )
        for earlier in runtime_operations[:-1]:
            if earlier.kind == "global-store":
                raise DecodeError(
                    "runtime initializer global-store must be the final operation"
                )
        if runtime_root >= operation_count - 1:
            raise DecodeError("runtime initializer root must precede the global store")
        store = runtime_operations[-1]
        if (
            store.kind != "global-store"
            or store.definition != definition_key
            or store.type.digest != type_info.digest
            or store.operand_a != runtime_root
        ):
            raise DecodeError("runtime initializer must end with a matching global store")
        dependency_count = cur.count()
        seen_runtime_dependencies = set()
        for _ in range(dependency_count):
            dependency_key = _parse_definition_key_frame(cur)
            if dependency_key == definition_key:
                raise DecodeError("runtime initializer dependency references itself")
            if dependency_key in seen_runtime_dependencies:
                raise DecodeError("duplicate runtime initializer dependency key")
            seen_runtime_dependencies.add(dependency_key)
            runtime_dependencies.append(dependency_key)
    elif kind_code == 0x12 and mutability == "mutable":
        raise DecodeError("mutable static binding lacks a runtime initializer")
    if mutability == "mutable" and kind_code != 0x12:
        raise DecodeError("mutable module global must be a static binding")
    if mutability == "const" and not constant_present:
        raise DecodeError("immutable module global lacks a static constant image")
    cur.done()
    return GlobalDeclaration(
        definition_key=definition_key,
        definition_kind=DEFINITION_KINDS[kind_code],
        mutability=mutability,
        type=type_info,
        constant=constant,
        dependencies=dependencies,
        source_ordinal=source_ordinal,
        linkage=linkage,
        visibility=visibility,
        record_bytes=data,
        runtime_initialized=runtime_initialized,
        runtime_root=runtime_root,
        runtime_operations=runtime_operations,
        runtime_dependencies=runtime_dependencies,
        mutability_offset=mutability_offset,
        dependencies_offset=dependencies_offset,
        source_ordinal_offset=source_ordinal_offset,
    )


@dataclass
class InstanceRecord:
    index: int
    symbol: str
    identity: bytes
    body: Function


@dataclass
class InitializationPlanEdge:
    kind: str
    requester: bytes
    dependency: bytes


@dataclass
class InitializationPlanBinding:
    module: bytes
    definition_key: bytes
    source_ordinal: int
    dependencies: list[bytes]


@dataclass
class InitializationPlan:
    crate_key: bytes
    modules: list[bytes]
    edges: list[InitializationPlanEdge]
    bindings: list[InitializationPlanBinding]


@dataclass
class Module:
    revision: str
    functions: list[Function]
    types: dict[bytes, TypeInfo]
    dump_lines: list[str]
    module_count: int = 1
    instances: list[InstanceRecord] = field(default_factory=list)
    globals: list[GlobalDeclaration] = field(default_factory=list)
    initialization_plan: Optional[InitializationPlan] = None
    raw_dump: str = ""

    @property
    def revision_digest(self) -> bytes:
        return bytes.fromhex(self.revision)


def validate_module_global_references(module: Module) -> None:
    """Require global rvalues to target static declarations with matching types."""

    by_key: dict[bytes, GlobalDeclaration] = {}
    for index, declaration in enumerate(module.globals):
        if declaration.source_ordinal != index:
            raise DecodeError("module global source ordinals are not dense")
        if declaration.definition_key in by_key:
            raise DecodeError("duplicate module global definition key")
        by_key[declaration.definition_key] = declaration
    for declaration in module.globals:
        for operation in declaration.runtime_operations:
            if operation.kind == "global-load":
                if operation.definition == declaration.definition_key:
                    raise DecodeError("runtime global-load references its own binding")
                target = by_key.get(operation.definition)
                if target is None:
                    raise DecodeError(
                        "runtime global-load target is not a declared module global"
                    )
                if target.definition_kind != "static" or target.mutability != "mutable":
                    raise DecodeError(
                        "runtime global-load target is not a mutable static binding"
                    )
                if operation.type.digest != target.type.digest:
                    raise DecodeError(
                        "runtime global-load type disagrees with target declaration"
                    )
                if target.source_ordinal >= declaration.source_ordinal:
                    raise DecodeError(
                        "runtime global-load target does not precede its declaration"
                    )
            elif operation.kind == "literal":
                if operation.constant is None:
                    raise DecodeError("runtime literal lacks a constant value")
        for dependency_key in declaration.runtime_dependencies:
            dependency = by_key.get(dependency_key)
            if dependency is None:
                continue
            if (
                dependency.mutability == "mutable"
                and dependency.source_ordinal >= declaration.source_ordinal
            ):
                raise DecodeError(
                    "runtime initializer dependency does not precede its declaration"
                )
    bodies = list(module.functions) + [instance.body for instance in module.instances]
    for function in bodies:
        for block in function.blocks:
            for statement in block.statements:
                if statement.kind != "assign" or statement.rvalue is None:
                    continue
                rvalue = statement.rvalue
                if rvalue.kind not in ("global-load", "global-addr"):
                    continue
                if rvalue.function_definition is None:
                    raise DecodeError("global rvalue lacks a global definition")
                declaration = by_key.get(rvalue.function_definition)
                if declaration is None:
                    raise DecodeError("global rvalue references an undeclared module global")
                if declaration.definition_kind != "static":
                    raise DecodeError("global rvalue references a non-static module global")
                if rvalue.kind == "global-load":
                    if rvalue.projections:
                        raise DecodeError("global-load rvalue cannot carry projections")
                    if rvalue.result_type is None or rvalue.result_type.digest != declaration.type.digest:
                        raise DecodeError(
                            "global-load result type disagrees with global declaration"
                        )
                    continue
                current_type = declaration.type
                for projection in rvalue.projections:
                    if projection.kind not in ("field", "index"):
                        raise DecodeError(
                            "global-address projection kind is not allowed: "
                            f"{projection.kind}"
                        )
                    if projection.input_type.digest != current_type.digest:
                        raise DecodeError(
                            "global-address projection input type disagrees with projected global"
                        )
                    current_type = projection.result_type
                if (
                    rvalue.result_type is None
                    or rvalue.result_type.kind != "reference"
                    or rvalue.result_type.mutability != 1
                    or rvalue.result_type.referent != current_type.digest
                ):
                    raise DecodeError(
                        "global-address result type disagrees with projected global"
                    )


_PLAN_MANIFEST_DOMAIN = b"zom.mir-initialization-plan\x00"
_PLAN_EDGE_KINDS = {
    0x01: "import",
    0x02: "foreign-reexport",
    0x03: "module-alias",
    0x04: "binding-dependency",
}


def decode_initialization_plan_record(data: bytes) -> InitializationPlan:
    if not data.startswith(_PLAN_MANIFEST_DOMAIN):
        raise DecodeError("invalid MIR initialization plan manifest domain")
    cur = _Cursor(data[len(_PLAN_MANIFEST_DOMAIN):])
    crate_key = cur.byte_string()
    if not crate_key:
        raise DecodeError("MIR initialization plan crate key is empty")
    module_count = cur.count()
    if module_count == 0:
        raise DecodeError("MIR initialization plan has no module nodes")
    modules: list[bytes] = []
    module_ordinal: dict[bytes, int] = {}
    for _ in range(module_count):
        module_key = cur.byte_string()
        if not module_key or module_key in module_ordinal:
            raise DecodeError("MIR initialization plan module key is invalid")
        module_ordinal[module_key] = len(modules)
        modules.append(module_key)
    edge_count = cur.count()
    edges: list[InitializationPlanEdge] = []
    previous_edge: Optional[tuple[bytes, bytes, int]] = None
    for _ in range(edge_count):
        kind_code = cur.u8()
        if kind_code not in _PLAN_EDGE_KINDS:
            raise DecodeError(
                f"MIR initialization plan edge kind is invalid: {kind_code}"
            )
        requester = cur.byte_string()
        dependency = cur.byte_string()
        if requester not in module_ordinal or dependency not in module_ordinal:
            raise DecodeError("MIR initialization plan edge references an undeclared module")
        if module_ordinal[dependency] >= module_ordinal[requester]:
            raise DecodeError("MIR initialization plan edge violates topological order")
        order_key = (requester, dependency, kind_code)
        if previous_edge is not None and order_key <= previous_edge:
            raise DecodeError("MIR initialization plan edges are not canonically sorted")
        previous_edge = order_key
        edges.append(
            InitializationPlanEdge(
                kind=_PLAN_EDGE_KINDS[kind_code],
                requester=requester,
                dependency=dependency,
            )
        )
    binding_count = cur.count()
    bindings: list[InitializationPlanBinding] = []
    ordinals: dict[bytes, int] = {}
    definitions: dict[bytes, set[bytes]] = {}
    previous_binding: Optional[tuple[bytes, int]] = None
    for _ in range(binding_count):
        module_key = cur.byte_string()
        if module_key not in module_ordinal:
            raise DecodeError("MIR initialization plan binding references an undeclared module")
        definition_key = _parse_definition_key_frame(cur)
        source_ordinal = cur.u32()
        expected = ordinals.get(module_key, 0)
        if source_ordinal != expected:
            raise DecodeError("MIR initialization plan source ordinal is not dense")
        ordinals[module_key] = expected + 1
        module_definitions = definitions.setdefault(module_key, set())
        if definition_key in module_definitions:
            raise DecodeError("duplicate MIR initialization plan definition key")
        module_definitions.add(definition_key)
        dependency_count = cur.count()
        dependencies = []
        seen_dependencies = set()
        for _ in range(dependency_count):
            dependency_key = _parse_definition_key_frame(cur)
            if dependency_key == definition_key:
                raise DecodeError("MIR initialization plan dependency references itself")
            if dependency_key in seen_dependencies:
                raise DecodeError("duplicate MIR initialization plan dependency key")
            seen_dependencies.add(dependency_key)
            dependencies.append(dependency_key)
        order_key = (module_key, source_ordinal)
        if previous_binding is not None and order_key <= previous_binding:
            raise DecodeError("MIR initialization plan bindings are not canonically sorted")
        previous_binding = order_key
        bindings.append(
            InitializationPlanBinding(
                module=module_key,
                definition_key=definition_key,
                source_ordinal=source_ordinal,
                dependencies=dependencies,
            )
        )
    cur.done()
    return InitializationPlan(
        crate_key=crate_key,
        modules=modules,
        edges=edges,
        bindings=bindings,
    )


_MODULE_HEADER = re.compile(
    r"^=== module ([0-9]+) revision ([0-9a-f]{64}) functions ([0-9]+) ===$"
)
_FUNCTION_HEADER = re.compile(r"^--- function ([0-9]+) bytes ([1-9][0-9]*) ---$")
_GLOBALS_HEADER = re.compile(r"^=== module ([0-9]+) globals ([1-9][0-9]*) ===$")
_GLOBAL_HEADER = re.compile(r"^--- global ([0-9]+) bytes ([1-9][0-9]*) ---$")
_PLAN_HEADER = re.compile(
    r"^=== module ([0-9]+) initialization plan bytes ([1-9][0-9]*) ===$"
)
_INSTANCE_HEADER = re.compile(
    r"^=== module ([0-9]+) instances ([1-9][0-9]*) ===$"
)
_INSTANCE_RECORD = re.compile(
    r"^--- instance ([0-9]+) symbol ([A-Za-z0-9_.$-]+) identity ([1-9][0-9]*) bytes "
    r"body ([1-9][0-9]*) bytes ---$"
)
_HEX_LINE = re.compile(r"^[0-9a-f]+$")


def _decode_hex_line(line: str, expected_size: int) -> bytes:
    if len(line) > MAX_HEX_LINE:
        raise DecodeError("Built MIR hex line is too large")
    if not line or len(line) % 2 != 0 or _HEX_LINE.fullmatch(line) is None:
        raise DecodeError("malformed Built MIR hex line")
    try:
        data = bytes.fromhex(line)
    except ValueError as error:
        raise DecodeError("malformed Built MIR hex line") from error
    if len(data) != expected_size:
        raise DecodeError("Built MIR record size does not match header")
    if not data:
        raise DecodeError("empty Built MIR function record")
    return data


def _validate_function_structure(function: Function) -> None:
    if not function.blocks:
        raise DecodeError("Built MIR function has no blocks")
    local_ids = {local.id for local in function.locals}
    if len(local_ids) != len(function.locals):
        raise DecodeError("duplicate local id in Built MIR function")
    scope_ids = {scope.id for scope in function.source_scopes}
    if len(scope_ids) != len(function.source_scopes):
        raise DecodeError("duplicate source scope id in Built MIR function")
    for scope in function.source_scopes:
        if scope.parent is not None and scope.parent not in scope_ids:
            raise DecodeError("source scope parent is not declared")
    for local in function.locals:
        if local.source_scope not in scope_ids:
            raise DecodeError("local source scope is not declared")
    block_ids = {block.id for block in function.blocks}
    if len(block_ids) != len(function.blocks):
        raise DecodeError("duplicate block id in Built MIR function")
    expected_block_ids = set(range(1, len(function.blocks) + 1))
    if block_ids != expected_block_ids:
        raise DecodeError("block ids are not dense from one")
    for block in function.blocks:
        if block.source_scope not in scope_ids:
            raise DecodeError("block source scope is not declared")
        for statement in block.statements:
            _validate_statement(statement, local_ids, block_ids)
        _validate_terminator(block.terminator, local_ids, block_ids)


def _validate_place(place: Place, local_ids: set[int]) -> None:
    if place.local not in local_ids:
        raise DecodeError("place references an undeclared local")
    for projection in place.projections:
        if projection.kind == "index" and projection.index_local not in local_ids:
            raise DecodeError("index projection references an undeclared local")


def _validate_operand(operand: Operand, local_ids: set[int]) -> None:
    if operand.kind in ("copy", "move") and operand.place is not None:
        _validate_place(operand.place, local_ids)


def _validate_rvalue(value: Rvalue, local_ids: set[int]) -> None:
    for attr in ("operand", "left", "right", "source", "payload"):
        operand = getattr(value, attr)
        if operand is not None:
            _validate_operand(operand, local_ids)
    if value.kind == "nominal-aggregate":
        for _, operand in value.elements:
            _validate_operand(operand, local_ids)
    elif value.kind in ("tuple-aggregate", "array-aggregate", "closure-environment"):
        for operand in value.elements:
            _validate_operand(operand, local_ids)
    elif value.kind == "discriminant" and value.place is not None:
        _validate_place(value.place, local_ids)
    elif value.kind == "take-closure-environment" and value.place is not None:
        _validate_place(value.place, local_ids)
    elif value.kind == "global-addr":
        for projection in value.projections:
            if projection.kind == "index" and projection.index_local not in local_ids:
                raise DecodeError("global-addr index projection references an undeclared local")


def _validate_statement(statement: Statement, local_ids: set[int], block_ids: set[int]) -> None:
    if statement.destination is not None:
        _validate_place(statement.destination, local_ids)
    if statement.rvalue is not None:
        _validate_rvalue(statement.rvalue, local_ids)
    if statement.source is not None:
        _validate_place(statement.source, local_ids)
    if statement.local is not None and statement.kind in ("storage-live", "storage-dead"):
        if statement.local not in local_ids:
            raise DecodeError("storage statement references an undeclared local")


def _validate_terminator(terminator: Terminator, local_ids: set[int], block_ids: set[int]) -> None:
    if terminator.destination is not None:
        _validate_place(terminator.destination, local_ids)
    for operand in terminator.arguments:
        _validate_operand(operand, local_ids)
    if terminator.value is not None and terminator.kind != "unreachable":
        _validate_operand(terminator.value, local_ids)
    if terminator.discriminant is not None:
        _validate_operand(terminator.discriminant, local_ids)
    if terminator.function is not None:
        _validate_operand(terminator.function, local_ids)
    if terminator.argument is not None:
        _validate_operand(terminator.argument, local_ids)
    if terminator.handle is not None:
        _validate_operand(terminator.handle, local_ids)
    targets = []
    if terminator.kind == "goto":
        targets.append(terminator.target)
    elif terminator.kind == "switch":
        targets.extend(arm.target for arm in terminator.arms)
        targets.append(terminator.default_target)
    else:
        if terminator.normal_target is not None:
            targets.append(terminator.normal_target)
        if terminator.unwind_target is not None:
            targets.append(terminator.unwind_target)
    for target in targets:
        if target is not None and target not in block_ids:
            raise DecodeError(f"terminator target {target} is not a declared block")


def decode_dump(text: str) -> Module:
    """Decode the textual hex dump produced by ``zomc compile --emit=mir``."""

    lines = text.splitlines()
    if not lines:
        raise DecodeError("empty Built MIR dump")
    types: dict[bytes, TypeInfo] = {}
    functions: list[Function] = []
    instances: list[InstanceRecord] = []
    globals_list: list[GlobalDeclaration] = []
    initialization_plan: Optional[InitializationPlan] = None
    index = 0
    module_count = 0
    revision = None
    while index < len(lines):
        line = lines[index]
        match = _MODULE_HEADER.fullmatch(line)
        if not match:
            raise DecodeError(f"unexpected Built MIR dump line: {line[:120]!r}")
        module_index = int(match.group(1))
        module_revision = match.group(2)
        function_count = int(match.group(3))
        if module_index != module_count:
            raise DecodeError("module headers are not dense from zero")
        if module_count == 0:
            revision = module_revision
        module_count += 1
        index += 1
        first_function_expected = 0
        for function_offset in range(function_count):
            if index >= len(lines):
                raise DecodeError("truncated Built MIR dump before function header")
            header = _FUNCTION_HEADER.fullmatch(lines[index])
            if not header:
                raise DecodeError(f"invalid Built MIR function header: {lines[index][:120]!r}")
            function_index = int(header.group(1))
            byte_count = int(header.group(2))
            expected_index = first_function_expected + function_offset
            if function_index != expected_index:
                raise DecodeError("function index is not sequential")
            index += 1
            if index >= len(lines):
                raise DecodeError("truncated Built MIR dump before function payload")
            record = _decode_hex_line(lines[index], byte_count)
            function = decode_function_record(record, types)
            function.hex_line_index = index
            functions.append(function)
            index += 1
        module_globals: list[GlobalDeclaration] = []
        if index < len(lines):
            globals_match = _GLOBALS_HEADER.fullmatch(lines[index])
            if globals_match:
                if int(globals_match.group(1)) != module_index:
                    raise DecodeError("globals section module index mismatch")
                global_count = int(globals_match.group(2))
                index += 1
                for global_offset in range(global_count):
                    if index >= len(lines):
                        raise DecodeError("truncated Built MIR dump before global header")
                    global_header = _GLOBAL_HEADER.fullmatch(lines[index])
                    if not global_header:
                        raise DecodeError(
                            f"invalid Built MIR global header: {lines[index][:120]!r}"
                        )
                    if int(global_header.group(1)) != global_offset:
                        raise DecodeError("global index is not sequential")
                    byte_count = int(global_header.group(2))
                    index += 1
                    if index >= len(lines):
                        raise DecodeError("truncated Built MIR dump before global payload")
                    record = _decode_hex_line(lines[index], byte_count)
                    global_decl = decode_global_record(record, types, global_offset)
                    global_decl.hex_line_index = index
                    module_globals.append(global_decl)
                    index += 1
        globals_list.extend(module_globals)
        if index >= len(lines):
            raise DecodeError("truncated Built MIR dump before initialization plan section")
        plan_header = _PLAN_HEADER.fullmatch(lines[index])
        if not plan_header:
            raise DecodeError(
                f"invalid Built MIR initialization plan header: {lines[index][:120]!r}"
            )
        if int(plan_header.group(1)) != module_index:
            raise DecodeError("initialization plan section module index mismatch")
        plan_byte_count = int(plan_header.group(2))
        index += 1
        if index >= len(lines):
            raise DecodeError("truncated Built MIR dump before initialization plan payload")
        plan_bytes = _decode_hex_line(lines[index], plan_byte_count)
        plan = decode_initialization_plan_record(plan_bytes)
        if initialization_plan is None:
            initialization_plan = plan
        elif (
            initialization_plan.crate_key != plan.crate_key
            or initialization_plan.modules != plan.modules
            or [(edge.kind, edge.requester, edge.dependency) for edge in initialization_plan.edges]
            != [(edge.kind, edge.requester, edge.dependency) for edge in plan.edges]
            or [
                (binding.module, binding.definition_key, binding.source_ordinal, binding.dependencies)
                for binding in initialization_plan.bindings
            ]
            != [
                (binding.module, binding.definition_key, binding.source_ordinal, binding.dependencies)
                for binding in plan.bindings
            ]
        ):
            raise DecodeError("module initialization plan manifests disagree")
        index += 1
        if index < len(lines) and _INSTANCE_HEADER.fullmatch(lines[index]):
            while index < len(lines):
                header_match = _INSTANCE_HEADER.fullmatch(lines[index])
                if not header_match:
                    break
                if int(header_match.group(1)) != module_index:
                    raise DecodeError("instance section module index mismatch")
                instance_count = int(header_match.group(2))
                index += 1
                for instance_index in range(instance_count):
                    if index >= len(lines):
                        raise DecodeError("truncated Built MIR instance section")
                    record_header = _INSTANCE_RECORD.fullmatch(lines[index])
                    if not record_header:
                        raise DecodeError("invalid Built MIR instance header")
                    if int(record_header.group(1)) != instance_index:
                        raise DecodeError("instance index is not sequential")
                    identity_size = int(record_header.group(3))
                    body_size = int(record_header.group(4))
                    index += 1
                    if index >= len(lines):
                        raise DecodeError("truncated Built MIR instance identity")
                    identity = _decode_hex_line(lines[index], identity_size)
                    index += 1
                    if index >= len(lines):
                        raise DecodeError("truncated Built MIR instance body")
                    body_bytes = _decode_hex_line(lines[index], body_size)
                    body = decode_function_record(body_bytes, types)
                    instances.append(
                        InstanceRecord(
                            index=instance_index,
                            symbol=record_header.group(2),
                            identity=identity,
                            body=body,
                        )
                    )
                    index += 1
    if revision is None:
        raise DecodeError("Built MIR dump has no module header")
    module = Module(
        revision=revision,
        functions=functions,
        types=types,
        dump_lines=lines,
        module_count=module_count,
        instances=instances,
        globals=globals_list,
        initialization_plan=initialization_plan,
        raw_dump=text,
    )
    validate_module_global_references(module)
    return module


def decode_dump_file(path: Path) -> Module:
    try:
        text = path.read_text(encoding="ascii", errors="strict")
    except UnicodeDecodeError as error:
        raise DecodeError("Built MIR dump is not ASCII") from error
    return decode_dump(text)


def render_dump_from_lines(lines: list[str]) -> str:
    """Render dump lines with a single trailing newline."""

    return "\n".join(lines) + "\n"


def sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()
