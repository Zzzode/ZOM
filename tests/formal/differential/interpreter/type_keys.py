"""Independent semantic type key decoding for the Layer 3b reference model.

The canonical type keys embedded in Built MIR records are length-framed byte
strings whose payload starts with ``zom.semantic-type-key\\0``.  Child types
are referenced by their 32-byte SHA-256 digest.  This module decodes the
closed type-key algebra without importing compiler code and marks shapes that
the reference interpreter does not model so callers can fail closed.
"""

from __future__ import annotations

import hashlib
from dataclasses import dataclass, field
from typing import Any, Optional

TYPE_DOMAIN = b"zom.semantic-type-key\0"
MAX_SEQUENCE = 1 << 20

TYPE_KINDS = (
    "primitive",
    "tuple",
    "object",
    "dynamic-array",
    "slice",
    "fixed-array",
    "function",
    "nominal",
    "type-parameter",
    "union",
    "intersection",
    "reference",
    "pointer",
    "existential",
    "interface-bound",
    "interface-self",
)

PRIMITIVES = (
    "i8",
    "i16",
    "i32",
    "i64",
    "u8",
    "u16",
    "u32",
    "u64",
    "isize",
    "usize",
    "f32",
    "f64",
    "bool",
    "char",
    "str",
    "unit",
    "never",
    "any",
    "null",
)

SIGNED_INTEGERS = {"i8": 8, "i16": 16, "i32": 32, "i64": 64, "isize": 64}
UNSIGNED_INTEGERS = {"u8": 8, "u16": 16, "u32": 32, "u64": 64, "usize": 64}
SUPPORTED_PRIMITIVES = (
    set(SIGNED_INTEGERS) | set(UNSIGNED_INTEGERS) | {"bool", "unit", "never"}
)


class TypeDecodeError(ValueError):
    """Raised when a canonical semantic type key is malformed."""


@dataclass
class TypeInfo:
    """Decoded shape of one canonical semantic type key."""

    raw: bytes
    digest: bytes
    kind: str
    primitive: Optional[str] = None
    primitive_kind: Optional[int] = None
    signed: Optional[bool] = None
    bits: Optional[int] = None
    mutability: Optional[int] = None
    referent: Optional[bytes] = None
    element: Optional[bytes] = None
    length: Optional[int] = None
    elements: Optional[list[bytes]] = None
    definition: Optional[bytes] = None
    arguments: Optional[list[bytes]] = None
    parameters: Optional[list[bytes]] = None
    success: Optional[bytes] = None
    raises: Optional[bytes] = None
    fields: list[dict[str, Any]] = field(default_factory=list)
    unsupported_reason: Optional[str] = None

    @property
    def digest_hex(self) -> str:
        return self.digest.hex()


class _Reader:
    def __init__(self, data: bytes, offset: int = 0, end: Optional[int] = None):
        self.data = data
        self.offset = offset
        self.end = len(data) if end is None else end

    def take(self, size: int) -> bytes:
        if size < 0 or self.offset + size > self.end:
            raise TypeDecodeError("truncated semantic type key")
        result = self.data[self.offset : self.offset + size]
        self.offset += size
        return result

    def u8(self) -> int:
        return self.take(1)[0]

    def u32(self) -> int:
        return int.from_bytes(self.take(4), "big")

    def u64(self) -> int:
        return int.from_bytes(self.take(8), "big")

    def byte_string(self) -> bytes:
        size = self.u64()
        if size > MAX_SEQUENCE:
            raise TypeDecodeError("semantic type byte string is too large")
        return self.take(size)

    def digest(self) -> bytes:
        return self.take(32)

    def count(self) -> int:
        value = self.u64()
        if value > MAX_SEQUENCE:
            raise TypeDecodeError("semantic type sequence is too large")
        return value

    def remaining(self) -> int:
        return self.end - self.offset

    def done(self) -> None:
        if self.offset != self.end:
            raise TypeDecodeError("trailing bytes in semantic type key")


def _mutability(value: int) -> int:
    if value not in (0x01, 0x02):
        raise TypeDecodeError(f"invalid type mutability tag {value}")
    return value


def decode_type_key(raw: bytes) -> TypeInfo:
    """Decode one canonical semantic type key strictly."""

    if not raw.startswith(TYPE_DOMAIN):
        raise TypeDecodeError("semantic type key domain mismatch")
    reader = _Reader(raw, len(TYPE_DOMAIN))
    tag = reader.u8()
    if not 1 <= tag <= len(TYPE_KINDS):
        raise TypeDecodeError(f"unknown semantic type tag {tag}")
    kind = TYPE_KINDS[tag - 1]
    info = TypeInfo(raw=raw, digest=hashlib.sha256(raw).digest(), kind=kind)

    if kind == "primitive":
        primitive_tag = reader.u8()
        if not 1 <= primitive_tag <= len(PRIMITIVES):
            raise TypeDecodeError(f"unknown primitive type tag {primitive_tag}")
        name = PRIMITIVES[primitive_tag - 1]
        info.primitive = name
        info.primitive_kind = primitive_tag
        if name in SIGNED_INTEGERS:
            info.signed = True
            info.bits = SIGNED_INTEGERS[name]
        elif name in UNSIGNED_INTEGERS:
            info.signed = False
            info.bits = UNSIGNED_INTEGERS[name]
        elif name == "bool":
            info.signed = False
            info.bits = 1
        reader.done()
        return info

    if kind == "tuple":
        count = reader.count()
        if count == 0:
            raise TypeDecodeError("tuple type must not be empty")
        info.elements = [reader.digest() for _ in range(count)]
        reader.done()
        return info

    if kind == "object":
        count = reader.count()
        fields: list[dict[str, Any]] = []
        for _ in range(count):
            name = reader.byte_string()
            field_type = reader.digest()
            mutability = _mutability(reader.u8())
            presence = reader.u8()
            if presence not in (0x01, 0x02):
                raise TypeDecodeError(f"invalid field presence tag {presence}")
            fields.append(
                {
                    "name": name,
                    "type": field_type,
                    "mutability": mutability,
                    "presence": presence,
                }
            )
        info.fields = fields
        reader.done()
        return info

    if kind == "dynamic-array":
        info.element = reader.digest()
        reader.done()
        return info

    if kind == "slice":
        info.element = reader.digest()
        reader.done()
        return info

    if kind == "fixed-array":
        info.element = reader.digest()
        info.length = reader.u64()
        if info.length > MAX_SEQUENCE:
            raise TypeDecodeError("fixed array length is too large")
        reader.done()
        return info

    if kind == "function":
        count = reader.count()
        info.parameters = [reader.digest() for _ in range(count)]
        info.success = reader.digest()
        present = reader.u8()
        if present not in (0x00, 0x01):
            raise TypeDecodeError("invalid optional raises tag")
        if present:
            info.raises = reader.digest()
        reader.done()
        return info

    if kind == "nominal":
        info.definition = reader.take(32)
        count = reader.count()
        info.arguments = [reader.digest() for _ in range(count)]
        reader.done()
        return info

    if kind in ("union", "intersection"):
        count = reader.count()
        if count < 2:
            raise TypeDecodeError(f"{kind} type must have at least two alternatives")
        info.elements = [reader.digest() for _ in range(count)]
        reader.done()
        return info

    if kind in ("reference", "pointer"):
        info.mutability = _mutability(reader.u8())
        info.referent = reader.digest()
        reader.done()
        return info

    # TypeParameter, Existential, InterfaceBound, and InterfaceSelf are known
    # tags whose payload algebra is outside the Tier 0 model.  The key frame
    # fixes the extent, so retain the opaque payload and fail closed on use.
    info.unsupported_reason = f"unsupported type shape: {kind}"
    info.elements = []
    _ = reader.take(reader.remaining())
    return info


def integer_type_info(type_info: Optional[TypeInfo]) -> Optional[TypeInfo]:
    """Return the type when it is a supported signed or unsigned integer."""

    if type_info is None:
        return None
    if type_info.kind != "primitive":
        return None
    if type_info.primitive in SIGNED_INTEGERS or type_info.primitive in UNSIGNED_INTEGERS:
        return type_info
    return None


def is_integer_type(type_info: Optional[TypeInfo]) -> bool:
    return integer_type_info(type_info) is not None


def is_supported_scalar_type(type_info: Optional[TypeInfo]) -> bool:
    if type_info is None or type_info.unsupported_reason is not None:
        return False
    if type_info.kind == "primitive":
        return type_info.primitive in SUPPORTED_PRIMITIVES
    return False
