#!/usr/bin/env python3
"""Render the Built MIR dump of a single-source fixture for FileCheck.

Follow the framing in compiler/mir/mir-encoding.cc. Resolve callable
identities through the records in the same dump and use source spans to
label them. The rendered text excludes paths, digests, and opaque frames.
"""

from __future__ import annotations

import argparse
import hashlib
from pathlib import Path
import re


TYPE_DOMAIN = b"zom.semantic-type-key\0"
MAX_SEQUENCE = 1 << 20
PRIMITIVES = (
    "i8", "i16", "i32", "i64", "u8", "u16", "u32", "u64", "isize", "usize",
    "f32", "f64", "bool", "char", "str", "unit", "never", "any", "null",
)
TYPE_KINDS = (
    "primitive", "tuple", "object", "array", "slice", "fixed-array", "function",
    "nominal", "type-parameter", "union", "intersection", "reference", "pointer",
    "existential", "interface-bound", "interface-self",
)
LOCAL_KINDS = ("temporary", "result", "local", "parameter")
CAPTURE_MODES = ("shared", "mutable", "move", "copy")
COMPARISONS = ("eq", "ne", "lt", "le", "gt", "ge")
ARITHMETIC = ("add", "sub", "mul", "div", "rem", "pow", "shl", "shr",
              "ushr", "and", "or", "xor")
COERCION_SITES = (
    "annotated-initializer", "argument", "return", "aggregate-field",
    "assignment-rhs", "conditional-then", "conditional-else",
    "explicit-dyn-annotation",
)


class Record:
    def __init__(self, data: bytes):
        self.data = data
        self.offset = 0

    def take(self, size: int) -> bytes:
        end = self.offset + size
        if end > len(self.data):
            raise ValueError("truncated Built MIR record")
        data = self.data[self.offset:end]
        self.offset = end
        return data

    def number(self, width: int = 1) -> int:
        return int.from_bytes(self.take(width), "big")

    def count(self) -> int:
        return self.number(8)

    def frame(self) -> bytes:
        return self.take(self.count())

    def name(self, values: tuple[str, ...]) -> str:
        tag = self.number()
        if not 1 <= tag <= len(values):
            raise ValueError(f"unknown tag {tag} for {', '.join(values)}")
        return values[tag - 1]

    def present(self) -> bool:
        tag = self.number()
        if tag > 1:
            raise ValueError(f"invalid optional tag {tag}")
        return bool(tag)

    def local(self) -> str:
        return f"l{self.number(4)}"

    def block(self) -> str:
        return f"bb{self.number(4)}"

    def type_raw(self) -> tuple[bytes, str, dict]:
        key = self.frame()
        display, meta = decode_type_key(key)
        return key, display, meta

    def type(self) -> str:
        return self.type_raw()[1]

    def done(self) -> None:
        if self.offset != len(self.data):
            raise ValueError("trailing bytes in Built MIR record")


def decode_type_key(raw: bytes) -> tuple[str, dict]:
    if not raw.startswith(TYPE_DOMAIN):
        raise ValueError("invalid semantic type domain")
    payload = Record(raw[len(TYPE_DOMAIN):])
    kind = payload.name(TYPE_KINDS)
    meta: dict = {"kind": kind, "raw": raw}
    if kind == "primitive":
        primitive = payload.name(PRIMITIVES)
        payload.done()
        return primitive, meta
    if kind in ("reference", "pointer"):
        mutability = payload.name(("const", "mutable"))
        referent = payload.take(32)
        payload.done()
        meta["mutability"] = mutability
        meta["referent"] = referent
        return f"{kind}-{mutability}", meta
    if kind == "tuple":
        count = payload.count()
        if count == 0:
            raise ValueError("tuple type must not be empty")
        for _ in range(count):
            payload.take(32)
        payload.done()
        return kind, meta
    if kind == "object":
        count = payload.count()
        for _ in range(count):
            payload.frame()
            payload.take(32)
            mutability = payload.number(1)
            if mutability not in (1, 2):
                raise ValueError(f"invalid field mutability tag {mutability}")
            presence = payload.number(1)
            if presence not in (1, 2):
                raise ValueError(f"invalid field presence tag {presence}")
        payload.done()
        return kind, meta
    if kind in ("array", "slice"):
        payload.take(32)
        payload.done()
        return kind, meta
    if kind == "fixed-array":
        payload.take(32)
        length = payload.number(8)
        if length > MAX_SEQUENCE:
            raise ValueError("fixed array length is too large")
        payload.done()
        meta["length"] = length
        return kind, meta
    if kind == "function":
        count = payload.count()
        for _ in range(count):
            payload.take(32)
        payload.take(32)
        present = payload.number(1)
        if present not in (0, 1):
            raise ValueError(f"invalid optional raises tag {present}")
        if present:
            payload.take(32)
        payload.done()
        return kind, meta
    if kind == "nominal":
        payload.take(32)
        count = payload.count()
        for _ in range(count):
            payload.take(32)
        payload.done()
        return kind, meta
    if kind in ("union", "intersection"):
        count = payload.count()
        if count < 2:
            raise ValueError(f"{kind} type must have at least two alternatives")
        for _ in range(count):
            payload.take(32)
        payload.done()
        return kind, meta
    meta["opaque"] = True
    return kind, meta


def constant(record: Record) -> str:
    payload = Record(record.frame())
    value = constant_value(payload)
    if value != "opaque":
        payload.done()
    return value


def constant_value(payload: Record) -> str:
    tag = payload.number()
    if tag == 1:
        sign = payload.name(("", "-"))
        return sign + str(int.from_bytes(payload.frame(), "big"))
    if tag == 3:
        return "true" if payload.present() else "false"
    if tag in (6, 7):
        return "null" if tag == 6 else "unit"
    if tag in (8, 9):
        parts = []
        for _ in range(payload.count()):
            value = constant_value(payload)
            if value == "opaque":
                return value
            parts.append(value)
        left, right = ("(", ")") if tag == 8 else ("[", "]")
        return f"{left}{', '.join(parts)}{right}"
    # Other constant kinds remain opaque inside their bounded frame.
    return "opaque"


def strict_constant_value(payload: Record) -> str:
    tag = payload.number()
    if tag == 1:
        sign = payload.name(("", "-"))
        magnitude = payload.frame()
        if sign == "-" and not magnitude:
            raise ValueError("negative constant has empty magnitude")
        if magnitude and magnitude[0] == 0:
            raise ValueError("constant magnitude has a leading zero byte")
        return sign + str(int.from_bytes(magnitude, "big"))
    if tag == 2:
        width = payload.number()
        if width == 1:
            payload.take(4)
        elif width == 2:
            payload.take(8)
        else:
            raise ValueError(f"invalid float width tag {width}")
        return "float"
    if tag == 3:
        return "true" if payload.present() else "false"
    if tag == 4:
        payload.take(4)
        return "char"
    if tag == 5:
        payload.frame()
        return "string"
    if tag == 6:
        return "null"
    if tag == 7:
        return "unit"
    if tag in (8, 9):
        count = payload.count()
        if count > MAX_SEQUENCE:
            raise ValueError("constant sequence is too large")
        parts = [strict_constant_value(payload) for _ in range(count)]
        left, right = ("(", ")") if tag == 8 else ("[", "]")
        return f"{left}{', '.join(parts)}{right}"
    if tag == 10:
        count = payload.count()
        if count > MAX_SEQUENCE:
            raise ValueError("object constant sequence is too large")
        for _ in range(count):
            payload.frame()
            strict_constant_value(payload)
        return "object"
    if tag == 11:
        payload.take(32)
        count = payload.count()
        if count > MAX_SEQUENCE:
            raise ValueError("enum constant sequence is too large")
        for _ in range(count):
            strict_constant_value(payload)
        return "enum"
    raise ValueError(f"unknown constant tag {tag}")


def strict_constant(record: Record) -> str:
    payload = Record(record.frame())
    value = strict_constant_value(payload)
    payload.done()
    return value


RUNTIME_OPS = (
    "literal", "global-load", "unary", "binary", "array-aggregate",
    "struct-aggregate", "enum-variant", "global-store",
)
UNARY_OPS = (1, 2, 3, 4)
BINARY_OPS = tuple(range(0x0C, 0x11)) + tuple(range(0x12, 0x22))


def decode_runtime_initializer_node(
    record: Record, index: int, global_type_key: bytes
) -> dict:
    kind = record.number()
    if kind < 1 or kind > len(RUNTIME_OPS):
        raise ValueError(f"invalid runtime initializer op kind {kind}")
    type_key, _display, _meta = record.type_raw()
    node = {"kind": RUNTIME_OPS[kind - 1], "type_key": type_key}
    if kind == 1:
        node["constant"] = strict_constant(record)
    elif kind == 2:
        definition = record.frame()
        if len(definition) != 32:
            raise ValueError("runtime global-load definition key is not 32 bytes")
        node["definition"] = definition
    elif kind == 3:
        operation = record.number()
        if operation not in UNARY_OPS:
            raise ValueError(f"invalid runtime unary operation {operation}")
        operand = record.number(4)
        if operand >= index:
            raise ValueError("runtime unary operand does not precede its node")
        node["operation"] = operation
        node["operand"] = operand
    elif kind == 4:
        operation = record.number()
        if operation not in BINARY_OPS:
            raise ValueError(f"invalid runtime binary operation {operation}")
        left = record.number(4)
        right = record.number(4)
        if left >= index or right >= index:
            raise ValueError("runtime binary operand does not precede its node")
        node["operation"] = operation
        node["operands"] = [left, right]
    elif kind in (5, 6, 7):
        if kind == 6:
            definition = record.frame()
            if len(definition) != 32:
                raise ValueError("runtime struct-aggregate definition key is not 32 bytes")
            node["definition"] = definition
        elif kind == 7:
            definition = record.frame()
            if len(definition) != 32:
                raise ValueError("runtime enum-variant definition key is not 32 bytes")
            node["definition"] = definition
        if kind == 6:
            field_count = record.count()
            if field_count == 0 or field_count > MAX_SEQUENCE:
                raise ValueError("invalid runtime struct-aggregate field count")
            fields = [record.frame() for _ in range(field_count)]
            if any(len(field) != 32 for field in fields):
                raise ValueError("runtime struct-aggregate field key is not 32 bytes")
            node["fields"] = fields
        operand_count = record.count()
        if operand_count == 0 or operand_count > MAX_SEQUENCE:
            raise ValueError("invalid runtime aggregate operand count")
        if kind == 6 and operand_count != len(node["fields"]):
            raise ValueError("runtime struct-aggregate field and operand counts differ")
        operands = [record.number(4) for _ in range(operand_count)]
        if any(operand >= index for operand in operands):
            raise ValueError("runtime aggregate operand does not precede its node")
        node["operands"] = operands
    elif kind == 8:
        definition = record.frame()
        if len(definition) != 32:
            raise ValueError("runtime global-store definition key is not 32 bytes")
        operand = record.number(4)
        if operand >= index:
            raise ValueError("runtime global-store operand does not precede its node")
        node["definition"] = definition
        node["operand"] = operand
    return node


def decode_global_record(record: Record, index: int) -> dict:
    definition_key = record.frame()
    if len(definition_key) != 32:
        raise ValueError("module global definition key is not 32 bytes")
    kind_code = record.number()
    if kind_code not in (0x11, 0x12):
        raise ValueError(f"invalid module global definition kind {kind_code}")
    mutability = record.name(("const", "mutable"))
    type_key, _type_display, _type_meta = record.type_raw()
    constant_present = record.present()
    constant_value = strict_constant(record) if constant_present else None
    dependency_count = record.count()
    dependencies = []
    seen_dependencies = set()
    for _ in range(dependency_count):
        dependency_key = record.frame()
        if len(dependency_key) != 32:
            raise ValueError("module global dependency key is not 32 bytes")
        if dependency_key == definition_key:
            raise ValueError("module global dependency references itself")
        if dependency_key in seen_dependencies:
            raise ValueError("duplicate module global dependency key")
        seen_dependencies.add(dependency_key)
        dependency_digest = record.take(32)
        dependencies.append((dependency_key, dependency_digest))
    source_ordinal = record.number(4)
    if source_ordinal != index:
        raise ValueError("module global source ordinal is not dense")
    linkage = record.name(("internal", "external"))
    visibility = record.name(("module", "external"))
    if not (
        (linkage == "internal" and visibility == "module")
        or (linkage == "external" and visibility == "external")
    ):
        raise ValueError("module global linkage and visibility disagree")
    runtime_initialized = record.present()
    runtime_root = None
    runtime_operations = []
    runtime_dependencies = []
    if runtime_initialized:
        if kind_code != 0x12 or mutability != "mutable" or linkage != "internal":
            raise ValueError("runtime initializer requires an internal mutable static binding")
        runtime_root = record.number(4)
        operation_count = record.count()
        if operation_count < 2 or operation_count > MAX_SEQUENCE:
            raise ValueError("invalid runtime initializer operation count")
        for operation_index in range(operation_count):
            runtime_operations.append(
                decode_runtime_initializer_node(record, operation_index, type_key)
            )
        for earlier in runtime_operations[:-1]:
            if earlier["kind"] == "global-store":
                raise ValueError(
                    "runtime initializer global-store must be the final operation"
                )
        if runtime_root >= operation_count - 1:
            raise ValueError("runtime initializer root must precede the global store")
        store = runtime_operations[-1]
        if (
            store["kind"] != "global-store"
            or store["definition"] != definition_key
            or store["type_key"] != type_key
            or store["operand"] != runtime_root
        ):
            raise ValueError("runtime initializer must end with a matching global store")
        runtime_dependency_count = record.count()
        if runtime_dependency_count > MAX_SEQUENCE:
            raise ValueError("invalid runtime initializer dependency count")
        seen_runtime_dependencies = set()
        for _ in range(runtime_dependency_count):
            dependency_key = record.frame()
            if len(dependency_key) != 32:
                raise ValueError("runtime initializer dependency key is not 32 bytes")
            if dependency_key == definition_key:
                raise ValueError("runtime initializer dependency references itself")
            if dependency_key in seen_runtime_dependencies:
                raise ValueError("duplicate runtime initializer dependency key")
            seen_runtime_dependencies.add(dependency_key)
            runtime_dependencies.append(dependency_key)
    else:
        if kind_code == 0x12 and mutability == "mutable":
            raise ValueError("mutable static binding lacks a runtime initializer")
    if mutability == "mutable" and kind_code != 0x12:
        raise ValueError("mutable module global must be a static binding")
    if mutability == "const" and not constant_present:
        raise ValueError("immutable module global lacks a static constant image")
    record.done()
    return {
        "definition_key": definition_key,
        "kind": kind_code,
        "mutability": mutability,
        "type_key": type_key,
        "constant_present": constant_present,
        "constant_value": constant_value,
        "dependencies": dependencies,
        "source_ordinal": source_ordinal,
        "linkage": linkage,
        "visibility": visibility,
        "runtime_initialized": runtime_initialized,
        "runtime_root": runtime_root,
        "runtime_operations": runtime_operations,
        "runtime_dependencies": runtime_dependencies,
    }


PLAN_MANIFEST_DOMAIN = b"zom.mir-initialization-plan\x00"


def decode_initialization_plan_record(data: bytes) -> dict:
    if not data.startswith(PLAN_MANIFEST_DOMAIN):
        raise ValueError("invalid MIR initialization plan manifest domain")
    record = Record(data[len(PLAN_MANIFEST_DOMAIN):])
    crate_key = record.frame()
    if len(crate_key) == 0:
        raise ValueError("MIR initialization plan crate key is empty")
    module_count = record.count()
    if module_count == 0 or module_count > MAX_SEQUENCE:
        raise ValueError("MIR initialization plan module count is invalid")
    modules = []
    module_ordinal = {}
    for _ in range(module_count):
        module_key = record.frame()
        if len(module_key) == 0 or module_key in module_ordinal:
            raise ValueError("MIR initialization plan module key is invalid")
        module_ordinal[module_key] = len(modules)
        modules.append(module_key)
    edge_count = record.count()
    if edge_count > MAX_SEQUENCE:
        raise ValueError("MIR initialization plan edge count is invalid")
    edges = []
    previous_edge = None
    for _ in range(edge_count):
        kind = record.number()
        if kind not in (1, 2, 3, 4):
            raise ValueError(f"invalid MIR initialization plan edge kind {kind}")
        requester = record.frame()
        dependency = record.frame()
        if requester not in module_ordinal or dependency not in module_ordinal:
            raise ValueError("MIR initialization plan edge endpoint is undeclared")
        if module_ordinal[dependency] >= module_ordinal[requester]:
            raise ValueError("MIR initialization plan edge violates topological order")
        order_key = (requester, dependency, kind)
        if previous_edge is not None and order_key <= previous_edge:
            raise ValueError("MIR initialization plan edges are not canonically sorted")
        previous_edge = order_key
        edges.append({"kind": kind, "requester": requester, "dependency": dependency})
    binding_count = record.count()
    if binding_count > MAX_SEQUENCE:
        raise ValueError("MIR initialization plan binding count is invalid")
    bindings = []
    ordinals = {}
    definitions = {}
    previous_binding = None
    for _ in range(binding_count):
        module_key = record.frame()
        if module_key not in module_ordinal:
            raise ValueError("MIR initialization plan binding module is undeclared")
        definition_key = record.frame()
        if len(definition_key) != 32:
            raise ValueError("MIR initialization plan definition key is not 32 bytes")
        source_ordinal = record.number(4)
        expected = ordinals.get(module_key, 0)
        if source_ordinal != expected:
            raise ValueError("MIR initialization plan source ordinal is not dense")
        ordinals[module_key] = expected + 1
        module_definitions = definitions.setdefault(module_key, set())
        if definition_key in module_definitions:
            raise ValueError("duplicate MIR initialization plan definition key")
        module_definitions.add(definition_key)
        dependency_count = record.count()
        if dependency_count > MAX_SEQUENCE:
            raise ValueError("MIR initialization plan dependency count is invalid")
        dependencies = []
        seen_dependencies = set()
        for _ in range(dependency_count):
            dependency_key = record.frame()
            if len(dependency_key) != 32:
                raise ValueError("MIR initialization plan dependency key is not 32 bytes")
            if dependency_key == definition_key:
                raise ValueError("MIR initialization plan dependency references itself")
            if dependency_key in seen_dependencies:
                raise ValueError("duplicate MIR initialization plan dependency key")
            seen_dependencies.add(dependency_key)
            dependencies.append(dependency_key)
        order_key = (module_key, source_ordinal)
        if previous_binding is not None and order_key <= previous_binding:
            raise ValueError("MIR initialization plan bindings are not canonically sorted")
        previous_binding = order_key
        bindings.append(
            {
                "module": module_key,
                "definition_key": definition_key,
                "source_ordinal": source_ordinal,
                "dependencies": dependencies,
            }
        )
    record.done()
    return {
        "crate_key": crate_key,
        "modules": modules,
        "edges": edges,
        "bindings": bindings,
    }


def require_static_global(
    global_key: bytes, globals_by_key: dict[bytes, dict], operation: str
) -> dict:
    declaration = globals_by_key.get(global_key)
    if declaration is None:
        raise ValueError(f"{operation} references an undeclared module global")
    if declaration["kind"] != 0x12:
        raise ValueError(f"{operation} references a non-static module global")
    return declaration


def place(record: Record) -> str:
    record.frame()  # Root type.
    record.frame()  # Result type.
    result = record.local()
    for _ in range(record.count()):
        tag = record.number()
        record.frame()  # Input type.
        record.frame()  # Result type.
        match tag:
            case 1 | 4:
                record.frame()  # Field or variant identity.
                result += ".field" if tag == 1 else ".variant"
            case 2:
                result += f"[{record.local()}]"
            case 3:
                result += ".deref"
            case 5:
                result += f"[{record.number(4)}..{record.number(4)}]"
            case 6:
                result += f".{record.number(4)}"
                if record.present():
                    record.frame()
            case _:
                raise ValueError(f"unknown projection tag {tag}")
    return result


def operand(record: Record) -> str:
    kind = record.name(("copy", "move", "const"))
    if kind == "const":
        return f"{record.type()}:{constant(record)}"
    return f"{kind} {place(record)}"


def callee(record: Record, names: dict[bytes, str]) -> str:
    key = record.frame()
    if len(key) == 32:
        return names.get(key, "external")
    instance = Record(key)
    domain = instance.number()
    if domain == 0x43:
        if len(instance.frame()) != 32:
            raise ValueError("invalid C declaration key")
        symbol = instance.frame().decode("ascii")
        instance.done()
        return f"extern-cdecl {symbol}"
    if domain != 0x4D:
        raise ValueError("invalid instance identity domain")
    definition = instance.frame()
    instance.frame()  # Substitution.
    instance.frame()  # Witnesses.
    instance.done()
    return names.get(definition, "external") + "<instance>"


def rvalue(
    record: Record, names: dict[bytes, str], globals_by_key: dict[bytes, dict]
) -> str:
    tag = record.number()
    match tag:
        case 1:
            return "use " + operand(record)
        case 2:
            record.frame()  # Nominal type definition.
            kind = record.type()
            elements = []
            for _ in range(record.count()):
                record.frame()  # Field identity.
                elements.append(operand(record))
            return f"aggregate {kind} ({', '.join(elements)})"
        case 3 | 4:
            op = record.name(COMPARISONS if tag == 3 else ARITHMETIC)
            left, right, result = operand(record), operand(record), record.type()
            return f"{op} {left}, {right} -> {result}"
        case 5:
            source, source_type, target_type = operand(record), record.type(), record.type()
            if record.present():
                record.name(COERCION_SITES)  # CoercionSite is validated, not rendered.
            return f"erase {source} ({source_type} -> {target_type})"
        case 6:
            variant = record.number()
            union, success, residual = record.type(), record.type(), record.type()
            return f"error-union {variant} {union} ({success}, {residual}) {operand(record)}"
        case 7:
            index, source, result = record.number(4), operand(record), record.type()
            return f"extract-field {index} {source} -> {result}"
        case 8:
            return f"function-address {callee(record, names)} -> {record.type()}"
        case 9:
            return f"discriminant {place(record)} -> {record.type()}"
        case 10 | 11:
            kind = record.type()
            elements = [operand(record) for _ in range(record.count())]
            return f"{'tuple' if tag == 10 else 'array'} {kind} ({', '.join(elements)})"
        case 12:
            target, kind = callee(record, names), record.type()
            captures = [
                f"{record.name(CAPTURE_MODES)} {operand(record)}"
                for _ in range(record.count())
            ]
            return f"closure-environment {target} {kind} ({', '.join(captures)})"
        case 13:
            return f"take-closure-environment {place(record)} -> {record.type()}"
        case 14:
            conversions = {5: "reference-to-raw-const", 6: "reference-to-raw-mutable",
                           7: "raw-mut-to-const", 13: "raw-pointer-reinterpret"}
            conversion = conversions.get(record.number())
            if conversion is None:
                raise ValueError("unknown pointer conversion")
            source, source_type, target_type = operand(record), record.type(), record.type()
            return f"{conversion} {source} ({source_type} -> {target_type})"
        case 15:
            global_key = record.frame()
            if len(global_key) != 32:
                raise ValueError("global-load definition key is not 32 bytes")
            result_key, result, _ = record.type_raw()
            declaration = require_static_global(global_key, globals_by_key, "global-load")
            if result_key != declaration["type_key"]:
                raise ValueError("global-load result type disagrees with global declaration")
            return f"global-load {global_key.hex()} -> {result}"
        case 16:
            global_key = record.frame()
            if len(global_key) != 32:
                raise ValueError("global-address definition key is not 32 bytes")
            result_key, result, result_meta = record.type_raw()
            declaration = require_static_global(global_key, globals_by_key, "global-address")
            current_type_key = declaration["type_key"]
            suffix = ""
            for _ in range(record.count()):
                tag = record.number()
                input_key, _, _ = record.type_raw()
                projected_key, _, _ = record.type_raw()
                if input_key != current_type_key:
                    raise ValueError(
                        "global-address projection input type disagrees with projected global"
                    )
                current_type_key = projected_key
                if tag == 1:
                    field_key = record.frame()
                    if len(field_key) != 32:
                        raise ValueError("field projection key is not 32 bytes")
                    suffix += ".field"
                elif tag == 2:
                    index_local = record.number(4)
                    if index_local == 0:
                        raise ValueError("index projection local must be nonzero")
                    suffix += f"[l{index_local}]"
                else:
                    raise ValueError("unsupported global address projection")
            if result_meta.get("kind") != "reference" or result_meta.get("mutability") != "const":
                raise ValueError("global-address result type is not a const reference")
            if result_meta.get("referent") != hashlib.sha256(current_type_key).digest():
                raise ValueError("global-address result referent disagrees with projected type")
            return f"global-addr {global_key.hex()} -> {result}{suffix}"
        case _:
            raise ValueError(f"unknown rvalue tag {tag}")


def statement(
    record: Record, names: dict[bytes, str], globals_by_key: dict[bytes, dict]
) -> str:
    tag = record.number()
    match tag:
        case 1:
            destination, value = place(record), rvalue(record, names, globals_by_key)
            action = record.name(("initialize", "overwrite"))
            return f"{action} {destination} = {value}"
        case 2:
            return f"storage-live {record.local()}"
        case 3:
            return f"storage-dead {record.local()}"
        case 4:
            destination = place(record)
            mode = record.name(("shared", "mutable"))
            return f"borrow {mode} {destination} = {place(record)}"
        case 5:
            destination = place(record)
            record.frame()
            return f"set-discriminant {destination}"
        case 6:
            return f"deinitialize {place(record)}"
        case 7:
            action = record.name(("unsafe-enter", "unsafe-exit"))
            return f"{action} s{record.number(4)}"
        case _:
            raise ValueError(f"unknown statement tag {tag}")


def terminator(function: "Function", names: dict[bytes, str]) -> str:
    record = function.record
    kind = record.name((
        "return", "unreachable", "call", "goto", "switch",
        "indirect-call", "code-pointer-call", "task-spawn", "task-join",
    ))
    if kind == "return":
        return "return " + (operand(record) if record.present() else "unit")
    if kind == "unreachable":
        # The unreachable terminator records why the edge cannot execute:
        # plain = verified-impossible edge, forced-unwrap = RFC 0006 `!!`
        # panic boundary.
        subkind = record.name(("plain", "forced-unwrap"))
        if subkind == "plain":
            return "unreachable"
        start, end = function.span()
        return f"panic forced-unwrap bytes={start}..{end}"
    if kind == "goto":
        return f"goto {record.block()}"
    if kind == "switch":
        value = operand(record)
        arms = [f"{constant(record)}={record.block()}" for _ in range(record.count())]
        return f"switch {value} ({', '.join(arms)}) otherwise {record.block()}"
    if kind == "task-spawn":
        return (
            f"{kind} {callee(record, names)} ({operand(record)}) "
            f"-> {place(record)} then {record.block()}"
        )
    if kind == "task-join":
        return f"{kind} {operand(record)} -> {place(record)} then {record.block()}"
    if kind == "call":
        target = callee(record, names)
    elif kind == "indirect-call":
        record.frame()  # Interface identity.
        record.frame()  # Method identity.
        target = operand(record)
    else:
        target = operand(record)
    destination = place(record)
    effect = record.name(("ordinary", "activate", "consume"))
    if effect != "ordinary":
        effect += f" {record.local()}"
    arguments = [operand(record) for _ in range(record.count())]
    normal = record.block()
    unwind = f" unwind {record.block()}" if record.present() else ""
    return (f"{kind} {target} ({', '.join(arguments)}) -> {destination} "
            f"then {normal}{unwind} [{effect}]")


class Function:
    def __init__(self, data: bytes, source_path: Path, instance: bool):
        self.record = Record(data)
        self.owner = self.record.frame()
        self.record.name(("function",))
        self.kind = self.record.number()
        self.result = self.record.type()
        # A module encodes one SourceFileKey before each span. Its last
        # component is the length-framed fixture filename. Retain the opaque
        # key and require each following span to use that same key.
        filename = source_path.name.encode()
        tail = len(filename).to_bytes(8, "big") + filename
        end = data.index(tail, self.record.offset) + len(tail)
        self.source_key = data[self.record.offset:end]
        self.start, self.end = self.span()
        self.instance = instance

    def span(self) -> tuple[int, int]:
        record = self.record
        if record.take(len(self.source_key)) != self.source_key:
            raise ValueError("inconsistent Built MIR source key")
        return record.number(8), record.number(8)

    def render(
        self, name: str, names: dict[bytes, str], globals_by_key: dict[bytes, dict]
    ) -> None:
        record = self.record
        label = "instance" if self.instance else "function"
        print(f"{label} {name} -> {self.result} bytes={len(record.data)}")
        for _ in range(record.count()):
            record.number(4)  # Scope.
            if record.present():
                record.number(4)  # Parent scope.
            self.span()
        for _ in range(record.count()):
            local, kind, type_name = record.local(), record.name(LOCAL_KINDS), record.type()
            record.number(4)  # Source scope.
            self.span()
            print(f"  {kind} {local}: {type_name}")
        for _ in range(record.count()):
            block = record.block()
            record.number(4)  # Source scope.
            size = record.count()
            print(f"  block {block} statements={size}")
            for _ in range(size):
                print(f"    {statement(record, names, globals_by_key)}")
            print(f"    {terminator(self, names)}")
        record.done()
        print(f"end {label} {name}")


def read_dump(
    path: Path, source_path: Path
) -> tuple[list[Function], list[Function], dict[bytes, dict]]:
    lines = iter(path.read_text(encoding="utf-8").splitlines())

    def read(pattern: str) -> re.Match[str]:
        content = next(lines, "")
        match = re.fullmatch(pattern, content)
        if not match:
            raise ValueError(f"unexpected Built MIR line: {content[:100]!r}")
        return match

    def payload(size: str) -> bytes:
        data = bytes.fromhex(read(r"([0-9a-f]+)")[1])
        if len(data) != int(size):
            raise ValueError("incorrect Built MIR record size")
        return data

    count = int(read(r"=== module 0 revision [0-9a-f]+ functions ([0-9]+) ===")[1])
    functions = []
    for index in range(count):
        size = read(rf"--- function {index} bytes ([1-9][0-9]*) ---")[1]
        functions.append(Function(payload(size), source_path, instance=False))
    instances = []
    globals_by_key: dict[bytes, dict] = {}
    tail = next(lines, None)
    if tail is not None:
        global_header = re.fullmatch(r"=== module 0 globals ([1-9][0-9]*) ===", tail)
        if global_header:
            for index in range(int(global_header[1])):
                size = read(rf"--- global {index} bytes ([1-9][0-9]*) ---")[1]
                declaration = decode_global_record(Record(payload(size)), index)
                if declaration["definition_key"] in globals_by_key:
                    raise ValueError("duplicate module global definition key")
                globals_by_key[declaration["definition_key"]] = declaration
            tail = next(lines, None)
    if tail is None:
        raise ValueError("missing Built MIR initialization plan section")
    for declaration in globals_by_key.values():
        for operation in declaration["runtime_operations"]:
            if operation["kind"] == "global-load":
                if operation["definition"] == declaration["definition_key"]:
                    raise ValueError("runtime global-load references its own binding")
                target = globals_by_key.get(operation["definition"])
                if target is None:
                    raise ValueError(
                        "runtime global-load target is not a declared module global"
                    )
                if target["kind"] != 0x12 or target["mutability"] != "mutable":
                    raise ValueError("runtime global-load target is not a mutable static binding")
                if operation["type_key"] != target["type_key"]:
                    raise ValueError("runtime global-load type disagrees with target declaration")
                if target["source_ordinal"] >= declaration["source_ordinal"]:
                    raise ValueError(
                        "runtime global-load target does not precede its declaration"
                    )
        for dependency_key in declaration["runtime_dependencies"]:
            dependency = globals_by_key.get(dependency_key)
            if dependency is None:
                continue
            if (
                dependency["mutability"] == "mutable"
                and dependency["source_ordinal"] >= declaration["source_ordinal"]
            ):
                raise ValueError(
                    "runtime initializer dependency does not precede its declaration"
                )
    plan_header = re.fullmatch(
        r"=== module 0 initialization plan bytes ([1-9][0-9]*) ===", tail
    )
    if not plan_header:
        raise ValueError("expected the Built MIR initialization plan section")
    decode_initialization_plan_record(payload(plan_header[1]))
    tail = next(lines, None)
    if tail is not None:
        match = re.fullmatch(r"=== module 0 instances ([1-9][0-9]*) ===", tail)
        if not match:
            raise ValueError("expected the Built MIR instance section")
        for index in range(int(match[1])):
            header = read(
                rf"--- instance {index} symbol \S+ identity ([1-9][0-9]*) bytes "
                r"body ([1-9][0-9]*) bytes ---"
            )
            payload(header[1])
            instances.append(Function(payload(header[2]), source_path, instance=True))
        if next(lines, None) is not None:
            raise ValueError("trailing lines in the Built MIR dump")
    return functions, instances, globals_by_key


def render(path: Path, source_path: Path) -> None:
    source = source_path.read_bytes()
    functions, instances, globals_by_key = read_dump(path, source_path)
    declared = sorted(functions + instances, key=lambda function: function.start)
    names = {}
    closures = 0
    for function in declared:
        if function.owner in names:
            continue
        if not 0 <= function.start <= function.end <= len(source):
            raise ValueError("invalid Built MIR source span")
        if function.kind == 0x15:  # DefinitionKind::Closure.
            closures += 1
            names[function.owner] = f"closure{closures}"
        elif function.kind == 0x05:  # DefinitionKind::Destructor.
            names[function.owner] = "deinit"
        else:
            match = re.match(rb"(?:[a-z]+\s+)*fn\s+([A-Za-z_]\w*)",
                             source[function.start:function.end])
            if not match:
                raise ValueError("expected a named function at the Built MIR source span")
            names[function.owner] = match[1].decode("ascii")
    print(f"built-mir functions={len(functions)} instances={len(instances)}")
    for function in declared:
        function.render(names[function.owner], names, globals_by_key)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dump", type=Path)
    parser.add_argument("source", type=Path)
    args = parser.parse_args()
    try:
        render(args.dump, args.source)
    except (OSError, ValueError) as error:
        parser.exit(1, f"decode-built-mir: {error}\n")


if __name__ == "__main__":
    main()
