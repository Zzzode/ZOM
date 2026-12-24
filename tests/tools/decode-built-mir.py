#!/usr/bin/env python3
"""Render the Built MIR dump of a single-source fixture for FileCheck.

Follow the framing in compiler/mir/mir-encoding.cc. Resolve callable
identities through the records in the same dump and use source spans to
label them. The rendered text excludes paths, digests, and opaque frames.
"""

from __future__ import annotations

import argparse
from pathlib import Path
import re


TYPE_DOMAIN = b"zom.semantic-type-key\0"
PRIMITIVES = (
    "i8", "i16", "i32", "i64", "u8", "u16", "u32", "u64", "isize", "usize",
    "f32", "f64", "bool", "char", "str", "unit", "never", "any", "null",
)
TYPE_KINDS = (
    "primitive", "tuple", "object", "array", "slice", "fixed-array", "function",
    "nominal", "type-parameter", "union", "intersection", "reference", "pointer",
    "existential", "interface-bound", "interface-self",
)
LOCAL_KINDS = ("initializer-result", "temporary", "result", "local", "parameter")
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

    def type(self) -> str:
        key = self.frame()
        if not key.startswith(TYPE_DOMAIN):
            raise ValueError("invalid semantic type domain")
        payload = Record(key[len(TYPE_DOMAIN):])
        kind = payload.name(TYPE_KINDS)
        if kind == "primitive":
            return payload.name(PRIMITIVES)
        if kind in {"reference", "pointer"}:
            return f"{kind}-{payload.name(('const', 'mutable'))}"
        return kind

    def done(self) -> None:
        if self.offset != len(self.data):
            raise ValueError("trailing bytes in Built MIR record")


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


def rvalue(record: Record, names: dict[bytes, str]) -> str:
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
        case _:
            raise ValueError(f"unknown rvalue tag {tag}")


def statement(record: Record, names: dict[bytes, str]) -> str:
    tag = record.number()
    match tag:
        case 1:
            destination, value = place(record), rvalue(record, names)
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
        self.record.name(("module-initializer", "function"))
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

    def render(self, name: str, names: dict[bytes, str]) -> None:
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
                print(f"    {statement(record, names)}")
            print(f"    {terminator(self, names)}")
        record.done()
        print(f"end {label} {name}")


def read_dump(path: Path, source_path: Path) -> tuple[list[Function], list[Function]]:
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
    return functions, instances


def render(path: Path, source_path: Path) -> None:
    source = source_path.read_bytes()
    functions, instances = read_dump(path, source_path)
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
        function.render(names[function.owner], names)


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
