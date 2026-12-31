"""Operational reference machine over decoded Built MIR for Layer 3b.

The machine executes one single-module ``entry() -> i32`` function with
read-only and writable module globals, runs admitted runtime initialization
actions before the entry, and uses the abstract memory in memory.py.  It
records trace events for coverage and raises typed errors for definite UB/traps
(failed) versus unsupported or bound-exhausted behavior (unknown).
"""

from __future__ import annotations

from dataclasses import dataclass
import re
from typing import Any, Optional

from . import type_keys as sem_types
from .built_mir import (
    Callee,
    ConstValue,
    DecodeError,
    Function,
    Module,
    Operand,
    Place,
    Rvalue,
    Statement,
    Terminator,
    TypeInfo,
    validate_module_global_references,
)
from .events import Outcome, TraceEvents, format_forced_unwrap_panic
from .memory import (
    UNINIT,
    ArrayValue,
    BoolValue,
    BoundExhausted,
    ErrorUnionValue,
    FieldValue,
    FrameMemory,
    GlobalInitHooks,
    GlobalModel,
    IntValue,
    Memory,
    ModelError,
    NominalValue,
    PanicExit,
    ReferenceValue,
    TrapUB,
    TupleValue,
    UnitValue,
    UninitValue,
    UnsupportedModel,
)

SUPPORTED_TYPE_KINDS = {"primitive", "tuple", "fixed-array", "nominal", "union", "reference"}
SUPPORTED_RVALUES = {
    "use",
    "nominal-aggregate",
    "comparison",
    "arithmetic",
    "error-union",
    "extract-field",
    "discriminant",
    "tuple-aggregate",
    "array-aggregate",
    "global-load",
    "global-addr",
}
SUPPORTED_STATEMENTS = {
    "assign",
    "storage-live",
    "storage-dead",
    "borrow",
    "deinitialize",
    "unsafe-boundary",
}
SUPPORTED_TERMINATORS = {"return", "unreachable", "call", "goto", "switch"}
PROJECTION_NAMES = {
    "field": "field",
    "index": "index",
    "dereference": "dereference",
    "downcast": "downcast",
    "subslice": "subslice",
    "positional-field": "positional_field",
}
RVALUE_NAMES = {
    "use": "use",
    "nominal-aggregate": "nominal_aggregate",
    "comparison": "comparison",
    "arithmetic": "arithmetic",
    "error-union": "error_union",
    "extract-field": "extract_field",
    "discriminant": "discriminant",
    "tuple-aggregate": "tuple_aggregate",
    "array-aggregate": "array_aggregate",
    "global-load": "global_load",
    "global-addr": "global_addr",
}
STATEMENT_NAMES = {
    "assign": "assign",
    "storage-live": "storage_live",
    "storage-dead": "storage_dead",
    "borrow": "borrow",
    "deinitialize": "deinitialize",
    "unsafe-boundary": "unsafe_boundary",
}
META_MUTATIONS = {
    "arithmetic-add-as-sub",
    "comparison-invert-result",
    "constant-integer-increment",
    "entry-return-plus-one",
    "global-store-integer-increment",
}
_RUNTIME_UNARY_NAMES = {
    0x01: "plus",
    0x02: "neg",
    0x03: "not",
    0x04: "bitnot",
}
_RUNTIME_BINARY_NAMES = {
    0x0C: "add",
    0x0D: "sub",
    0x0E: "mul",
    0x0F: "div",
    0x10: "rem",
    0x12: "shl",
    0x13: "shr",
    0x14: "ushr",
    0x15: "and",
    0x16: "or",
    0x17: "xor",
    0x18: "logical-and",
    0x19: "logical-or",
}
_RUNTIME_COMPARISON_NAMES = {
    0x1A: "eq",
    0x1B: "ne",
    0x1C: "eq",
    0x1D: "ne",
    0x1E: "lt",
    0x1F: "le",
    0x20: "gt",
    0x21: "ge",
}


@dataclass
class Bounds:
    max_steps: int
    max_stack_depth: int
    max_allocations: int
    max_output_bytes: int


@dataclass
class _Frame:
    function: Function
    name: str
    memory: FrameMemory
    locals: dict[int, Any]


def _contains_reference(value: Any) -> bool:
    if isinstance(value, ReferenceValue):
        return True
    if isinstance(value, (TupleValue, ArrayValue)):
        return any(_contains_reference(element) for element in value.elements)
    if isinstance(value, NominalValue):
        return any(_contains_reference(item.value) for item in value.elements)
    if isinstance(value, ErrorUnionValue):
        return _contains_reference(value.payload)
    return False


def _int_bounds(type_info: TypeInfo) -> tuple[int, int]:
    bits = type_info.bits
    if bits is None:
        raise UnsupportedModel("integer type lacks a bit width")
    if type_info.signed:
        return -(1 << (bits - 1)), (1 << (bits - 1)) - 1
    return 0, (1 << bits) - 1


def _wrap_int(value: int, type_info: TypeInfo) -> int:
    bits = type_info.bits
    if bits is None:
        return value
    mask = (1 << bits) - 1
    masked = value & mask
    if type_info.signed and masked >= (1 << (bits - 1)):
        return masked - (1 << bits)
    return masked


def resolve_function_names(module: Module, source: bytes) -> dict[bytes, str]:
    names: dict[bytes, str] = {}
    hooks = GlobalInitHooks()
    for function in module.functions:
        if function.source_definition_kind == "static":
            hooks.check_module_initializer(function.owner_key)
            name = "module-initializer"
        elif function.source_definition_kind == "destructor":
            name = "deinit"
        elif function.source_definition_kind == "closure":
            name = "closure"
        else:
            span = function.source_span
            if span.start < 0 or span.end > len(source) or span.start > span.end:
                raise DecodeError("function source span is outside the source text")
            text = source[span.start : span.end]
            match = re.search(rb"\bfn\s+([A-Za-z_][A-Za-z0-9_]*)", text)
            if match is None:
                raise DecodeError("cannot resolve a named function from the MIR source span")
            name = match.group(1).decode("ascii")
        if function.owner_key in names:
            raise DecodeError("duplicate function owner key in Built MIR")
        names[function.owner_key] = name
        function.name = name
    return names


def _type_supported(
    type_info: TypeInfo,
    module: Module,
    seen: set[bytes],
) -> bool:
    if type_info.unsupported_reason is not None:
        return False
    if type_info.kind == "primitive":
        return type_info.primitive in sem_types.SUPPORTED_PRIMITIVES
    if type_info.kind not in SUPPORTED_TYPE_KINDS:
        return False
    if type_info.digest in seen:
        return True
    seen.add(type_info.digest)
    if type_info.kind == "nominal":
        return not type_info.arguments
    if type_info.kind == "tuple":
        return bool(type_info.elements) and all(
            _child_supported(digest, module, seen) for digest in type_info.elements
        )
    if type_info.kind == "fixed-array":
        return type_info.element is not None and _child_supported(
            type_info.element, module, seen
        )
    if type_info.kind == "union":
        return bool(type_info.elements) and all(
            _child_supported(digest, module, seen) for digest in type_info.elements
        )
    if type_info.kind == "reference":
        return type_info.referent is not None and _child_supported(
            type_info.referent, module, seen
        )
    return False


def _child_supported(digest: bytes, module: Module, seen: set[bytes]) -> bool:
    child = module.types.get(digest)
    if child is None:
        return False
    return _type_supported(child, module, seen)


def _is_trivial_destructor(function: Function) -> bool:
    if (
        function.result_type.kind != "primitive"
        or function.result_type.primitive != "unit"
    ):
        return False
    if len(function.blocks) != 1:
        return False
    block = function.blocks[0]
    if block.statements:
        return False
    terminator = block.terminator
    if terminator.kind != "return":
        return False
    if terminator.present:
        value = terminator.value
        if value is None or value.kind != "const" or value.constant is None:
            return False
        if value.constant.tag != "unit":
            return False
    return True


def _validate_runtime_operations(module: Module) -> None:
    globals_by_key = {declaration.definition_key: declaration for declaration in module.globals}
    for declaration in module.globals:
        if not declaration.runtime_initialized:
            continue
        operations = declaration.runtime_operations
        if len(operations) < 2 or operations[-1].kind != "global-store":
            raise DecodeError("runtime initializer lacks a terminal global store")
        if declaration.runtime_root is None or declaration.runtime_root >= len(operations) - 1:
            raise DecodeError("runtime initializer root must precede the global store")
        for index, operation in enumerate(operations):
            if operation.kind == "literal":
                if operation.constant is None:
                    raise DecodeError("runtime literal lacks a constant value")
                if not _type_supported(operation.type, module, set()):
                    raise UnsupportedModel("runtime literal type shape is not modeled")
                _validate_const(operation.constant, operation.type, module)
            elif operation.kind == "global-load":
                target = globals_by_key.get(operation.definition)
                if target is None:
                    raise UnsupportedModel(
                        "cross-module runtime initializer global-load is not modeled"
                    )
                if (
                    target.definition_kind != "static"
                    or target.mutability != "mutable"
                ):
                    raise DecodeError(
                        "runtime global-load target is not a mutable static binding"
                    )
            elif operation.kind == "unary":
                if operation.operation not in _RUNTIME_UNARY_NAMES:
                    raise DecodeError("invalid runtime unary operation tag")
                if operation.operand_a is None or operation.operand_a >= index:
                    raise DecodeError("runtime unary operand does not precede its node")
                if operation.type.kind != "primitive":
                    raise UnsupportedModel("runtime unary operand type is not modeled")
            elif operation.kind == "binary":
                comparison = operation.operation in _RUNTIME_COMPARISON_NAMES
                if not comparison and operation.operation not in _RUNTIME_BINARY_NAMES:
                    raise DecodeError("invalid runtime binary operation tag")
                if (
                    operation.operand_a is None
                    or operation.operand_b is None
                    or operation.operand_a >= index
                    or operation.operand_b >= index
                ):
                    raise DecodeError("runtime binary operand does not precede its node")
                if operation.type.kind != "primitive":
                    raise UnsupportedModel("runtime binary operand type is not modeled")
            elif operation.kind == "array-aggregate":
                if operation.type.kind != "fixed-array":
                    raise UnsupportedModel("runtime array aggregate type is not fixed-array")
                if (
                    operation.type.length is not None
                    and len(operation.operands) != operation.type.length
                ):
                    raise DecodeError("runtime array aggregate length disagrees with its type")
                if any(operand >= index for operand in operation.operands):
                    raise DecodeError("runtime aggregate operand does not precede its node")
            elif operation.kind == "struct-aggregate":
                if operation.type.kind != "nominal":
                    raise UnsupportedModel("runtime struct aggregate type is not nominal")
                if (
                    operation.definition is None
                    or operation.type.definition != operation.definition
                    or len(operation.fields) != len(operation.operands)
                ):
                    raise DecodeError("runtime struct aggregate fields disagree with its type")
                if any(operand >= index for operand in operation.operands):
                    raise DecodeError("runtime aggregate operand does not precede its node")
            elif operation.kind == "enum-variant":
                raise UnsupportedModel("runtime enum-variant initializer is not modeled")
            elif operation.kind == "global-store":
                if index != len(operations) - 1:
                    raise DecodeError("runtime global-store must be the final operation")
                if (
                    operation.definition != declaration.definition_key
                    or operation.type.digest != declaration.type.digest
                    or operation.operand_a != declaration.runtime_root
                ):
                    raise DecodeError("runtime global-store disagrees with its declaration")
            else:
                raise UnsupportedModel(f"runtime initializer operation is not modeled: {operation.kind}")


def validate_module(module: Module) -> None:
    hooks = GlobalInitHooks()
    if module.module_count != 1:
        hooks.check_multi_module()
    validate_module_global_references(module)
    _validate_runtime_operations(module)
    if module.instances:
        raise UnsupportedModel("generic monomorphized instance section is not modeled")
    for type_info in module.types.values():
        if not _type_supported(type_info, module, set()):
            if type_info.unsupported_reason is not None:
                raise UnsupportedModel(type_info.unsupported_reason)
            if type_info.kind == "primitive":
                raise UnsupportedModel(f"primitive type is not modeled: {type_info.primitive}")
            raise UnsupportedModel(f"type shape is not modeled: {type_info.kind}")
    function_by_owner: dict[bytes, Function] = {}
    for function in module.functions:
        if function.kind != "function":
            raise DecodeError(f"unknown MIR function kind: {function.kind}")
        if function.source_definition_kind == "destructor":
            if not _is_trivial_destructor(function):
                raise UnsupportedModel(
                    "nontrivial user deinit or destructor is OPEN and not modeled"
                )
        elif function.source_definition_kind == "closure":
            raise UnsupportedModel("closure functions are not modeled")
        elif function.source_definition_kind != "function":
            raise UnsupportedModel(
                f"definition kind is not modeled: {function.source_definition_kind}"
            )
        if function.owner_key in function_by_owner:
            raise DecodeError("duplicate function owner key")
        function_by_owner[function.owner_key] = function
        if not _type_supported(function.result_type, module, set()):
            raise UnsupportedModel("function result type shape is not modeled")
        for local in function.locals:
            if not _type_supported(local.type, module, set()):
                raise UnsupportedModel("local type shape is not modeled")
    for function in module.functions:
        for block in function.blocks:
            for statement in block.statements:
                _validate_statement(statement, module)
            _validate_terminator(block.terminator, module, function_by_owner)
    entry_functions = [f for f in module.functions if f.name == "entry"]
    if len(entry_functions) != 1:
        raise UnsupportedModel("single entry() -> i32 function is required")
    entry = entry_functions[0]
    parameters = [local for local in entry.locals if local.kind == "parameter"]
    if parameters:
        raise UnsupportedModel("entry() must not take parameters")
    result = entry.result_type
    if (
        result.kind != "primitive"
        or result.primitive != "i32"
        or not sem_types.is_integer_type(result)
    ):
        raise UnsupportedModel("entry() must return i32")


def _validate_place(place: Place) -> None:
    for projection in place.projections:
        if projection.kind in ("downcast", "subslice"):
            raise UnsupportedModel(f"place projection is not modeled: {projection.kind}")
        if projection.kind not in PROJECTION_NAMES:
            raise UnsupportedModel(f"place projection is not modeled: {projection.kind}")


def _validate_operand(operand: Operand, module: Module) -> None:
    if operand.kind in ("copy", "move"):
        if operand.place is None:
            raise DecodeError("copy or move operand lacks a place")
        _validate_place(operand.place)
    elif operand.kind == "const":
        if operand.constant_type is None or operand.constant is None:
            raise DecodeError("constant operand lacks a value or type")
        _validate_const(operand.constant, operand.constant_type, module)


def _validate_const(value: ConstValue, type_info: TypeInfo, module: Module) -> None:
    if not _type_supported(type_info, module, set()):
        raise UnsupportedModel("constant type shape is not modeled")
    if value.tag == "integer":
        if not sem_types.is_integer_type(type_info):
            raise TrapUB("integer constant does not have an integer type")
        low, high = _int_bounds(type_info)
        if not low <= value.value <= high:
            raise TrapUB("integer constant is outside its type range")
        return
    if value.tag == "bool":
        if type_info.kind != "primitive" or type_info.primitive != "bool":
            raise TrapUB("boolean constant does not have bool type")
        return
    if value.tag == "unit":
        if type_info.kind != "primitive" or type_info.primitive != "unit":
            raise TrapUB("unit constant does not have unit type")
        return
    if value.tag == "object":
        if type_info.kind != "nominal":
            raise TrapUB("object constant type mismatch")
        for _, child in value.fields:
            _validate_untyped_const(child)
        return
    if value.tag in ("tuple", "array"):
        if value.tag == "tuple":
            if type_info.kind != "tuple" or type_info.elements is None:
                raise TrapUB("tuple constant type mismatch")
            expected = type_info.elements
        else:
            if type_info.kind != "fixed-array" or type_info.element is None:
                raise TrapUB("array constant type mismatch")
            if type_info.length is not None and len(value.children) != type_info.length:
                raise TrapUB("array constant length mismatch")
            expected = [type_info.element] * len(value.children)
        if len(expected) != len(value.children):
            raise TrapUB("aggregate constant element count mismatch")
        for child, digest in zip(value.children, expected):
            child_type = module.types.get(digest)
            if child_type is None:
                raise UnsupportedModel("unresolved aggregate constant element type")
            _validate_const(child, child_type, module)
        return
    raise UnsupportedModel(f"constant tag is not modeled: {value.tag}")


def _validate_untyped_const(value: ConstValue) -> None:
    if value.tag in ("integer", "bool", "unit"):
        return
    if value.tag in ("tuple", "array"):
        for child in value.children:
            _validate_untyped_const(child)
        return
    if value.tag == "object":
        for _, child in value.fields:
            _validate_untyped_const(child)
        return
    raise UnsupportedModel(f"constant tag is not modeled: {value.tag}")


def _validate_rvalue(value: Rvalue, module: Module) -> None:
    if value.kind not in SUPPORTED_RVALUES:
        raise UnsupportedModel(f"rvalue kind is not modeled: {value.kind}")
    if value.operand is not None:
        _validate_operand(value.operand, module)
    if value.left is not None:
        _validate_operand(value.left, module)
    if value.right is not None:
        _validate_operand(value.right, module)
    if value.source is not None:
        _validate_operand(value.source, module)
    if value.payload is not None:
        _validate_operand(value.payload, module)
    if value.kind == "nominal-aggregate":
        for _, operand in value.elements:
            _validate_operand(operand, module)
    elif value.kind in ("tuple-aggregate", "array-aggregate"):
        for operand in value.elements:
            _validate_operand(operand, module)
    elif value.kind in ("discriminant",) and value.place is not None:
        _validate_place(value.place)
    elif value.kind in ("global-load", "global-addr"):
        if value.function_definition is None or value.result_type is None:
            raise DecodeError("global rvalue lacks a global definition or result type")
        if value.kind == "global-load":
            if value.projections:
                raise DecodeError("global-load rvalue cannot carry projections")
        else:
            if value.result_type.kind != "reference":
                raise DecodeError("global-address rvalue result is not a reference")
            for projection in value.projections:
                if projection.kind not in ("field", "index"):
                    raise DecodeError(
                        f"global-address projection is not allowed: {projection.kind}"
                    )


def _validate_statement(statement: Statement, module: Module) -> None:
    if statement.kind not in SUPPORTED_STATEMENTS:
        raise UnsupportedModel(f"statement kind is not modeled: {statement.kind}")
    if statement.destination is not None:
        _validate_place(statement.destination)
    if statement.source is not None:
        _validate_place(statement.source)
    if statement.rvalue is not None:
        _validate_rvalue(statement.rvalue, module)
    if statement.kind == "unsafe-boundary":
        raise UnsupportedModel("unsafe scope boundary is not modeled")


def _validate_terminator(
    terminator: Terminator,
    module: Module,
    function_by_owner: dict[bytes, Function],
) -> None:
    if terminator.kind not in SUPPORTED_TERMINATORS:
        raise UnsupportedModel(f"terminator kind is not modeled: {terminator.kind}")
    if terminator.value is not None and terminator.kind == "return":
        _validate_operand(terminator.value, module)
    if terminator.kind == "unreachable":
        if terminator.unreachable_kind not in ("plain", "forced-unwrap"):
            raise DecodeError("unknown unreachable subkind")
        if terminator.unreachable_kind == "forced-unwrap" and terminator.span is None:
            raise DecodeError("forced-unwrap panic lacks a span")
    if terminator.kind == "call":
        callee = terminator.callee
        if callee is None:
            raise DecodeError("call terminator lacks a callee")
        if callee.kind == "external-cdecl":
            GlobalInitHooks().check_external_symbol(callee.symbol or "")
            raise UnsupportedModel("extern Cdecl call is not modeled")
        if callee.kind == "instance":
            raise UnsupportedModel("generic instance call is not modeled")
        if callee.kind != "source" or callee.definition not in function_by_owner:
            raise UnsupportedModel("source call target is not present in this module")
        if terminator.effect != "ordinary":
            raise UnsupportedModel(f"call effect is not modeled: {terminator.effect}")
        if terminator.unwind_target is not None:
            raise UnsupportedModel("call unwind target is not modeled")
        if terminator.destination is not None:
            _validate_place(terminator.destination)
        for argument in terminator.arguments:
            _validate_operand(argument, module)
    if terminator.kind == "switch":
        if terminator.discriminant is None:
            raise DecodeError("switch terminator lacks a discriminant")
        _validate_operand(terminator.discriminant, module)


class Machine:
    def __init__(
        self,
        module: Module,
        source: bytes,
        bounds: Bounds,
        meta_mutation: Optional[str] = None,
    ):
        self.module = module
        self.source = source
        self.bounds = bounds
        self.meta_mutation = meta_mutation
        if meta_mutation is not None and meta_mutation not in META_MUTATIONS:
            raise ValueError(f"unknown interpreter meta mutation: {meta_mutation}")
        self.names = resolve_function_names(module, source)
        validate_module(module)
        for declaration in module.globals:
            if declaration.constant is not None:
                _validate_const(declaration.constant, declaration.type, module)
        self.globals_model = GlobalModel(module, self._global_constant_to_value)
        self.functions_by_owner = {function.owner_key: function for function in module.functions}
        self.functions_by_name = {function.name: function for function in module.functions}
        self.memory = Memory(bounds.max_allocations, globals_model=self.globals_model)
        self.events = TraceEvents()
        self.events.global_dependency_count = self.globals_model.dependency_count
        self.steps = 0
        self.depth = 0

    def _tick(self) -> None:
        self.steps += 1
        self.events.steps = self.steps
        if self.steps > self.bounds.max_steps:
            raise BoundExhausted("step-limit")

    def _record_place(self, place: Place) -> None:
        for projection in place.projections:
            self.events.add_projection(PROJECTION_NAMES[projection.kind])

    def run(self) -> tuple[Outcome, TraceEvents]:
        entry = self.functions_by_name["entry"]
        try:
            self._run_module_initialization()
            value = self._call_function(entry, [])
            if not isinstance(value, IntValue):
                raise TrapUB("entry() did not return an integer")
            exit_code = value.value
            if self.meta_mutation == "entry-return-plus-one":
                exit_code += 1
            return (
                Outcome(
                    exited=True,
                    exit_code=exit_code,
                    signal=None,
                    stdout="",
                    stderr="",
                ),
                self.events,
            )
        except PanicExit as panic:
            if len(panic.stderr.encode("utf-8")) > self.bounds.max_output_bytes:
                raise BoundExhausted("output-limit")
            return (
                Outcome(
                    exited=True,
                    exit_code=101,
                    signal=None,
                    stdout="",
                    stderr=panic.stderr,
                ),
                self.events,
            )
        finally:
            self.memory.release_all()

    def _run_module_initialization(self) -> None:
        for entry in self.globals_model.dynamic_actions:
            self._tick()
            self.events.add_initialization_action(entry.kind_label)
            self._execute_runtime_initializer(entry)

    def _execute_runtime_initializer(self, entry: Any) -> None:
        declaration = entry.declaration
        operations = declaration.runtime_operations
        values: list[Any] = []
        for index, operation in enumerate(operations):
            self._tick()
            self.events.add_runtime_operation(operation.kind)
            if operation.kind == "global-store":
                if index != len(operations) - 1:
                    raise DecodeError("runtime global-store must be the final operation")
                if (
                    operation.definition != entry.definition_key
                    or operation.type.digest != entry.type_info.digest
                    or operation.operand_a is None
                    or operation.operand_a >= len(values)
                ):
                    raise DecodeError("runtime global-store disagrees with its declaration")
                stored = values[operation.operand_a]
                if (
                    self.meta_mutation == "global-store-integer-increment"
                    and isinstance(stored, IntValue)
                ):
                    type_info = stored.type_info or operation.type
                    stored = IntValue(_wrap_int(stored.value + 1, type_info), type_info)
                self.memory.store_global(entry, stored, initialization="initialize")
                self.events.add_global_store(entry.kind_label)
                values.append(None)
                continue
            values.append(self._eval_runtime_operation(operation, values))
        if not operations or operations[-1].kind != "global-store":
            raise DecodeError("runtime initializer lacks a terminal global store")

    def _eval_runtime_operation(self, operation: Any, values: list[Any]) -> Any:
        kind = operation.kind
        if kind == "literal":
            if operation.constant is None:
                raise DecodeError("runtime literal lacks a constant value")
            return self._constant_to_value(operation.constant, operation.type)
        if kind == "global-load":
            if operation.definition is None:
                raise DecodeError("runtime global-load lacks a definition")
            target = self.globals_model.entry(operation.definition)
            if not target.writable or target.kind != "static":
                raise DecodeError("runtime global-load requires a writable static global")
            if operation.type.digest != target.type_info.digest:
                raise DecodeError("runtime global-load type disagrees with its target")
            self.events.add_global_access(target.kind_label, address_take=False)
            return self.memory.read_global(target)
        if kind == "unary":
            if operation.operand_a is None or operation.operand_a >= len(values):
                raise DecodeError("runtime unary operand index is out of range")
            return self._eval_runtime_unary(operation, values[operation.operand_a])
        if kind == "binary":
            if (
                operation.operand_a is None
                or operation.operand_b is None
                or operation.operand_a >= len(values)
                or operation.operand_b >= len(values)
            ):
                raise DecodeError("runtime binary operand index is out of range")
            return self._eval_runtime_binary(
                operation,
                values[operation.operand_a],
                values[operation.operand_b],
            )
        if kind == "array-aggregate":
            if operation.type.kind != "fixed-array":
                raise UnsupportedModel("runtime array aggregate type is not fixed-array")
            if any(operand >= len(values) for operand in operation.operands):
                raise DecodeError("runtime aggregate operand index is out of range")
            elements = tuple(values[operand] for operand in operation.operands)
            if operation.type.length is not None and len(elements) != operation.type.length:
                raise TrapUB("runtime array aggregate length does not match its type")
            return ArrayValue(operation.type.digest, elements)
        if kind == "struct-aggregate":
            if operation.type.kind != "nominal" or operation.definition is None:
                raise UnsupportedModel("runtime struct aggregate type is not nominal")
            if any(operand >= len(values) for operand in operation.operands):
                raise DecodeError("runtime aggregate operand index is out of range")
            if len(operation.fields) != len(operation.operands):
                raise DecodeError("runtime struct aggregate field count disagrees")
            elements = tuple(
                FieldValue(field_key, values[operand])
                for field_key, operand in zip(operation.fields, operation.operands)
            )
            return NominalValue(operation.definition, operation.type.digest, elements)
        if kind == "enum-variant":
            raise UnsupportedModel("runtime enum-variant initializer is not modeled")
        raise UnsupportedModel(f"runtime initializer operation is not modeled: {kind}")

    def _eval_runtime_unary(self, operation: Any, value: Any) -> Any:
        code = operation.operation
        if code == 0x01:
            if not isinstance(value, IntValue):
                raise TrapUB("runtime unary plus operand must be an integer")
            if not sem_types.is_integer_type(operation.type):
                raise UnsupportedModel("runtime unary plus type is not modeled")
            return IntValue(value.value, operation.type)
        if code == 0x02:
            if not isinstance(value, IntValue):
                raise TrapUB("runtime unary negation operand must be an integer")
            if not sem_types.is_integer_type(operation.type):
                raise UnsupportedModel("runtime unary negation type is not modeled")
            low, high = _int_bounds(operation.type)
            result = self._check_arithmetic_result(-value.value, operation.type, low, high)
            return IntValue(result, operation.type)
        if code == 0x03:
            if not isinstance(value, BoolValue):
                raise TrapUB("runtime logical not operand must be boolean")
            return BoolValue(not value.value)
        if code == 0x04:
            if not isinstance(value, IntValue):
                raise TrapUB("runtime bitwise not operand must be an integer")
            if not sem_types.is_integer_type(operation.type):
                raise UnsupportedModel("runtime bitwise not type is not modeled")
            bits = operation.type.bits or 0
            mask = (1 << bits) - 1
            raw = (~value.value) & mask
            if operation.type.signed and raw >= (1 << (bits - 1)):
                raw -= 1 << bits
            return IntValue(raw, operation.type)
        raise DecodeError(f"invalid runtime unary operation tag: {code}")

    def _eval_runtime_binary(self, operation: Any, left: Any, right: Any) -> Any:
        code = operation.operation
        if code in _RUNTIME_COMPARISON_NAMES:
            if not isinstance(left, (IntValue, BoolValue)) or not isinstance(
                right, (IntValue, BoolValue)
            ):
                raise TrapUB("runtime comparison operands must be scalar values")
            if isinstance(left, BoolValue) and isinstance(right, BoolValue):
                if code not in (0x1A, 0x1B, 0x1C, 0x1D):
                    raise TrapUB("runtime boolean ordering comparison is not modeled")
                result = (left.value == right.value) == (
                    _RUNTIME_COMPARISON_NAMES[code] == "eq"
                )
            elif isinstance(left, IntValue) and isinstance(right, IntValue):
                op_name = _RUNTIME_COMPARISON_NAMES[code]
                type_info = left.type_info or right.type_info
                if type_info is None or not sem_types.is_integer_type(type_info):
                    raise UnsupportedModel("runtime comparison operand type is not modeled")
                left_value = left.value
                right_value = right.value
                if not type_info.signed:
                    mask = (1 << (type_info.bits or 0)) - 1
                    left_value &= mask
                    right_value &= mask
                if op_name == "eq":
                    result = left_value == right_value
                elif op_name == "ne":
                    result = left_value != right_value
                elif op_name == "lt":
                    result = left_value < right_value
                elif op_name == "le":
                    result = left_value <= right_value
                elif op_name == "gt":
                    result = left_value > right_value
                elif op_name == "ge":
                    result = left_value >= right_value
                else:
                    raise DecodeError(f"unknown runtime comparison {op_name}")
            else:
                raise TrapUB("runtime comparison operand types disagree")
            if self.meta_mutation == "comparison-invert-result":
                result = not result
            return BoolValue(result)
        name = _RUNTIME_BINARY_NAMES.get(code)
        if name is None:
            raise DecodeError(f"invalid runtime binary operation tag: {code}")
        if name in ("logical-and", "logical-or"):
            if not isinstance(left, BoolValue) or not isinstance(right, BoolValue):
                raise TrapUB("runtime logical binary operands must be boolean")
            result = (
                left.value and right.value
                if name == "logical-and"
                else left.value or right.value
            )
            return BoolValue(result)
        if isinstance(left, BoolValue) and isinstance(right, BoolValue):
            if name not in ("and", "or", "xor"):
                raise TrapUB("runtime binary arithmetic operand must be an integer")
            if name == "and":
                result = left.value and right.value
            elif name == "or":
                result = left.value or right.value
            else:
                result = left.value != right.value
            return BoolValue(result)
        if not isinstance(left, IntValue) or not isinstance(right, IntValue):
            raise TrapUB("runtime binary arithmetic operands must be integers")
        if not sem_types.is_integer_type(operation.type):
            raise UnsupportedModel("runtime binary arithmetic type is not modeled")
        if self.meta_mutation == "arithmetic-add-as-sub" and name == "add":
            name = "sub"
        result = self._eval_arithmetic(name, left.value, right.value, operation.type)
        return IntValue(result, operation.type)

    def _call_function(self, function: Function, arguments: list[Any]) -> Any:
        if self.depth >= self.bounds.max_stack_depth:
            raise BoundExhausted("stack-depth-limit")
        name = function.name or "unknown"
        frame_memory = FrameMemory(function=function)
        parameters = sorted(
            (local for local in function.locals if local.kind == "parameter"),
            key=lambda local: local.id,
        )
        frame = _Frame(
            function=function,
            name=name,
            memory=frame_memory,
            locals={local.id: local for local in function.locals},
        )
        self.depth += 1
        try:
            self.memory.initialize_frame(frame_memory, parameters, arguments)
            current_block_id = function.blocks[0].id
            while True:
                block = function.block_by_id(current_block_id)
                if block is None:
                    raise TrapUB("execution reached an invalid block target")
                self.events.add_block(name, block.id)
                for statement in block.statements:
                    self._tick()
                    self._execute_statement(frame, statement)
                self._tick()
                action, payload = self._execute_terminator(frame, block.id, block.terminator)
                if action == "return":
                    value = payload
                    if _contains_reference(value):
                        raise UnsupportedModel("returning a reference value is not modeled")
                    return value
                if action == "goto":
                    current_block_id = payload
                    continue
                raise TrapUB("invalid terminator action")
        finally:
            self.memory.release_frame(frame_memory)
            self.depth -= 1

    def _execute_statement(self, frame: _Frame, statement: Statement) -> None:
        kind = statement.kind
        self.events.add_statement(STATEMENT_NAMES[kind])
        if kind == "storage-live":
            self.memory.storage_live(frame.memory, statement.local or 0)
            return
        if kind == "storage-dead":
            self.memory.storage_dead(frame.memory, statement.local or 0)
            return
        if kind == "assign":
            if statement.destination is None or statement.rvalue is None:
                raise DecodeError("assignment statement lacks operands")
            value = self._eval_rvalue(frame, statement.rvalue)
            self._record_place(statement.destination)
            self.memory.write_place(
                frame.memory,
                statement.destination,
                value,
                statement.initialization or "initialize",
            )
            return
        if kind == "borrow":
            if (
                statement.destination is None
                or statement.source is None
                or statement.borrow_kind is None
            ):
                raise DecodeError("borrow statement lacks operands")
            self._record_place(statement.source)
            self._record_place(statement.destination)
            self.memory.borrow_create(
                frame.memory,
                statement.destination,
                statement.source,
                statement.borrow_kind,
            )
            return
        if kind == "deinitialize":
            if statement.destination is None:
                raise DecodeError("deinitialize statement lacks a destination")
            self._record_place(statement.destination)
            self.memory.deinitialize_place(frame.memory, statement.destination)
            return
        raise UnsupportedModel(f"statement kind is not modeled: {kind}")

    def _execute_terminator(
        self, frame: _Frame, block_id: int, terminator: Terminator
    ) -> tuple[str, Any]:
        if terminator.kind == "return":
            self.events.add_terminator("return")
            if terminator.present and terminator.value is not None:
                return "return", self._eval_operand(frame, terminator.value)
            return "return", UnitValue()
        if terminator.kind == "goto":
            self.events.add_terminator("goto")
            target = terminator.target
            if target is None:
                raise DecodeError("goto terminator lacks a target")
            self.events.add_edge(frame.name, block_id, target)
            return "goto", target
        if terminator.kind == "switch":
            self.events.add_terminator("switch")
            if terminator.discriminant is None:
                raise DecodeError("switch terminator lacks a discriminant")
            discriminant = self._eval_operand(frame, terminator.discriminant)
            target = terminator.default_target
            for arm in terminator.arms:
                arm_value = self._constant_to_value(
                    arm.value, self._operand_type(terminator.discriminant)
                )
                if self._values_equal(discriminant, arm_value):
                    target = arm.target
                    break
            if target is None:
                raise DecodeError("switch terminator lacks a default target")
            self.events.add_edge(frame.name, block_id, target)
            return "goto", target
        if terminator.kind == "unreachable":
            self.events.add_terminator("unreachable")
            if terminator.unreachable_kind == "plain":
                raise TrapUB("executed plain unreachable terminator")
            if terminator.span is None:
                raise DecodeError("forced-unwrap panic lacks a span")
            self.events.add_panic("forced-unwrap")
            stderr = format_forced_unwrap_panic(terminator.span, self.source)
            raise PanicExit(stderr)
        if terminator.kind == "call":
            self.events.add_terminator("call")
            callee = terminator.callee
            if callee is None or callee.kind != "source" or callee.definition is None:
                raise UnsupportedModel("only direct source calls are modeled")
            target_function = self.functions_by_owner.get(callee.definition)
            if target_function is None:
                raise UnsupportedModel("direct call target is not in this module")
            arguments = [
                self._eval_operand(frame, argument) for argument in terminator.arguments
            ]
            self.events.add_call(target_function.name or "unknown")
            result_value = self._call_function(target_function, arguments)
            if terminator.destination is None:
                raise DecodeError("call terminator lacks a destination")
            self._record_place(terminator.destination)
            self.memory.write_place(
                frame.memory,
                terminator.destination,
                result_value,
                "overwrite",
            )
            target = terminator.normal_target
            if target is None:
                raise DecodeError("call terminator lacks a normal target")
            self.events.add_edge(frame.name, block_id, target)
            return "goto", target
        raise UnsupportedModel(f"terminator kind is not modeled: {terminator.kind}")

    # ------------------------------------------------------------------
    # Operands, constants, and rvalues
    # ------------------------------------------------------------------
    def _operand_type(self, operand: Optional[Operand]) -> Optional[TypeInfo]:
        if operand is None:
            return None
        if operand.kind == "const":
            return operand.constant_type
        if operand.place is not None:
            return operand.place.result_type
        return None

    def _eval_operand(self, frame: _Frame, operand: Operand) -> Any:
        if operand.kind == "copy":
            if operand.place is None:
                raise DecodeError("copy operand lacks a place")
            self._record_place(operand.place)
            value = self.memory.read_place(frame.memory, operand.place)
            return self.memory.copy_value(value)
        if operand.kind == "move":
            if operand.place is None:
                raise DecodeError("move operand lacks a place")
            self._record_place(operand.place)
            return self.memory.take_place(frame.memory, operand.place)
        if operand.kind == "const":
            if operand.constant is None or operand.constant_type is None:
                raise DecodeError("constant operand lacks a value or type")
            return self._constant_to_value(operand.constant, operand.constant_type)
        raise UnsupportedModel(f"operand kind is not modeled: {operand.kind}")

    def _constant_to_value(self, constant: ConstValue, type_info: TypeInfo) -> Any:
        if constant.tag == "integer":
            value = constant.value
            if self.meta_mutation == "constant-integer-increment":
                value = _wrap_int(value + 1, type_info)
            return IntValue(value=value, type_info=type_info)
        if constant.tag == "bool":
            return BoolValue(value=bool(constant.value))
        if constant.tag == "unit":
            return UnitValue()
        if constant.tag == "tuple":
            if type_info.elements is None:
                raise TrapUB("tuple constant lacks element types")
            if len(type_info.elements) != len(constant.children):
                raise TrapUB("tuple constant element count mismatch")
            children = []
            for child, digest in zip(constant.children, type_info.elements):
                child_type = self.module.types.get(digest)
                if child_type is None:
                    raise UnsupportedModel("unresolved tuple constant element type")
                children.append(self._constant_to_value(child, child_type))
            return TupleValue(type_info.digest, tuple(children))
        if constant.tag == "array":
            if type_info.element is None:
                raise TrapUB("array constant lacks an element type")
            if type_info.length is not None and len(constant.children) != type_info.length:
                raise TrapUB("array constant length mismatch")
            child_type = self.module.types.get(type_info.element)
            if child_type is None:
                raise UnsupportedModel("unresolved array constant element type")
            children = [self._constant_to_value(child, child_type) for child in constant.children]
            return ArrayValue(type_info.digest, tuple(children))
        if constant.tag == "object":
            if type_info.kind != "nominal":
                raise TrapUB("object constant lacks a nominal type")
            elements = tuple(
                FieldValue(field_key, self._untyped_const_to_value(child))
                for field_key, child in constant.fields
            )
            return NominalValue(
                definition=type_info.definition or b"",
                type_digest=type_info.digest,
                elements=elements,
            )
        raise UnsupportedModel(f"constant tag is not modeled: {constant.tag}")

    def _untyped_const_to_value(self, constant: ConstValue) -> Any:
        if constant.tag == "integer":
            return IntValue(value=constant.value)
        if constant.tag == "bool":
            return BoolValue(value=bool(constant.value))
        if constant.tag == "unit":
            return UnitValue()
        if constant.tag == "tuple":
            return TupleValue(
                None,
                tuple(self._untyped_const_to_value(child) for child in constant.children),
            )
        if constant.tag == "array":
            return ArrayValue(
                None,
                tuple(self._untyped_const_to_value(child) for child in constant.children),
            )
        if constant.tag == "object":
            return NominalValue(
                definition=b"",
                type_digest=None,
                elements=tuple(
                    FieldValue(field_key, self._untyped_const_to_value(child))
                    for field_key, child in constant.fields
                ),
            )
        raise UnsupportedModel(f"constant tag is not modeled: {constant.tag}")

    def _global_constant_to_value(self, constant: ConstValue, type_info: TypeInfo) -> Any:
        return self._constant_to_value(constant, type_info)

    def _values_equal(self, left: Any, right: Any) -> bool:
        if isinstance(left, IntValue) and isinstance(right, IntValue):
            return left.value == right.value
        if isinstance(left, BoolValue) and isinstance(right, BoolValue):
            return left.value == right.value
        if isinstance(left, UnitValue) and isinstance(right, UnitValue):
            return True
        return False

    def _eval_rvalue(self, frame: _Frame, rvalue: Rvalue) -> Any:
        kind = rvalue.kind
        if kind not in RVALUE_NAMES:
            raise UnsupportedModel(f"rvalue kind is not modeled: {kind}")
        self.events.add_rvalue(RVALUE_NAMES[kind])
        if kind == "use":
            if rvalue.operand is None:
                raise DecodeError("use rvalue lacks an operand")
            return self._eval_operand(frame, rvalue.operand)
        if kind == "nominal-aggregate":
            if rvalue.definition is None or rvalue.type is None:
                raise DecodeError("nominal aggregate lacks a definition or type")
            elements = []
            for field_key, operand in rvalue.elements:
                elements.append(FieldValue(field_key, self._eval_operand(frame, operand)))
            return NominalValue(
                definition=rvalue.definition,
                type_digest=rvalue.type.digest,
                elements=tuple(elements),
            )
        if kind == "tuple-aggregate":
            if rvalue.type is None:
                raise DecodeError("tuple aggregate lacks a type")
            elements = tuple(self._eval_operand(frame, operand) for operand in rvalue.elements)
            return TupleValue(rvalue.type.digest, elements)
        if kind == "array-aggregate":
            if rvalue.type is None:
                raise DecodeError("array aggregate lacks a type")
            elements = tuple(self._eval_operand(frame, operand) for operand in rvalue.elements)
            if rvalue.type.length is not None and len(elements) != rvalue.type.length:
                raise TrapUB("array aggregate length does not match its type")
            return ArrayValue(rvalue.type.digest, elements)
        if kind == "arithmetic":
            if rvalue.left is None or rvalue.right is None or rvalue.result_type is None:
                raise DecodeError("arithmetic rvalue lacks operands or result type")
            if rvalue.op is None:
                raise DecodeError("arithmetic rvalue lacks an operator")
            left = self._eval_operand(frame, rvalue.left)
            right = self._eval_operand(frame, rvalue.right)
            result_type = rvalue.result_type
            if not sem_types.is_integer_type(result_type):
                raise UnsupportedModel("arithmetic on a non-integer type is not modeled")
            if not isinstance(left, IntValue) or not isinstance(right, IntValue):
                raise TrapUB("arithmetic operands must be integers")
            effective_op = rvalue.op
            if self.meta_mutation == "arithmetic-add-as-sub" and effective_op == "add":
                effective_op = "sub"
            self.events.add_opcode(rvalue.op)
            result = self._eval_arithmetic(
                effective_op, left.value, right.value, result_type
            )
            return IntValue(result, result_type)
        if kind == "comparison":
            if rvalue.left is None or rvalue.right is None:
                raise DecodeError("comparison rvalue lacks operands")
            if rvalue.op is None:
                raise DecodeError("comparison rvalue lacks an operator")
            left = self._eval_operand(frame, rvalue.left)
            right = self._eval_operand(frame, rvalue.right)
            left_type = self._operand_type(rvalue.left)
            right_type = self._operand_type(rvalue.right)
            if left_type is None or right_type is None:
                raise UnsupportedModel("comparison operand type is unavailable")
            if left_type.kind == "primitive" and left_type.primitive == "bool":
                if rvalue.op not in ("eq", "ne"):
                    raise UnsupportedModel("boolean ordering comparison is not modeled")
                if not isinstance(left, BoolValue) or not isinstance(right, BoolValue):
                    raise TrapUB("boolean comparison operands must be boolean")
                result = (left.value == right.value) == (rvalue.op == "eq")
            else:
                if not sem_types.is_integer_type(left_type) or not sem_types.is_integer_type(
                    right_type
                ):
                    raise UnsupportedModel("comparison on a non-integer type is not modeled")
                if left_type.signed != right_type.signed or left_type.bits != right_type.bits:
                    raise UnsupportedModel("comparison operand integer types differ")
                if not isinstance(left, IntValue) or not isinstance(right, IntValue):
                    raise TrapUB("integer comparison operands must be integers")
                left_value = left.value
                right_value = right.value
                if not left_type.signed:
                    left_value &= (1 << left_type.bits) - 1
                    right_value &= (1 << right_type.bits) - 1
                if rvalue.op == "eq":
                    result = left_value == right_value
                elif rvalue.op == "ne":
                    result = left_value != right_value
                elif rvalue.op == "lt":
                    result = left_value < right_value
                elif rvalue.op == "le":
                    result = left_value <= right_value
                elif rvalue.op == "gt":
                    result = left_value > right_value
                elif rvalue.op == "ge":
                    result = left_value >= right_value
                else:
                    raise DecodeError(f"unknown comparison op {rvalue.op}")
            if self.meta_mutation == "comparison-invert-result":
                result = not result
            self.events.add_opcode(rvalue.op)
            return BoolValue(result)
        if kind == "error-union":
            if (
                rvalue.payload is None
                or rvalue.union_type is None
                or rvalue.success_type is None
                or rvalue.residual_type is None
                or rvalue.error_tag is None
            ):
                raise DecodeError("error-union rvalue lacks fields")
            payload = self._eval_operand(frame, rvalue.payload)
            return ErrorUnionValue(
                tag=rvalue.error_tag,
                payload=payload,
                union_type=rvalue.union_type.digest,
                success_type=rvalue.success_type.digest,
                residual_type=rvalue.residual_type.digest,
            )
        if kind == "extract-field":
            if rvalue.source is None or rvalue.field_index is None:
                raise DecodeError("extract-field rvalue lacks fields")
            source = self._eval_operand(frame, rvalue.source)
            index = rvalue.field_index
            if isinstance(source, ErrorUnionValue):
                if index != 1:
                    raise TrapUB("error-union extract-field index must be one")
                return source.payload
            if isinstance(source, TupleValue):
                if index < 0 or index >= len(source.elements):
                    raise TrapUB("extract-field index is out of bounds")
                return source.elements[index]
            if isinstance(source, ArrayValue):
                if index < 0 or index >= len(source.elements):
                    raise TrapUB("extract-field index is out of bounds")
                return source.elements[index]
            if isinstance(source, NominalValue):
                if index < 0 or index >= len(source.elements):
                    raise TrapUB("extract-field index is out of bounds")
                return source.elements[index].value
            raise TrapUB("extract-field requires an aggregate source")
        if kind == "discriminant":
            if rvalue.place is None or rvalue.result_type is None:
                raise DecodeError("discriminant rvalue lacks a place or result type")
            self._record_place(rvalue.place)
            source = self.memory.read_place(frame.memory, rvalue.place)
            if isinstance(source, ErrorUnionValue):
                return IntValue(source.tag, rvalue.result_type)
            if isinstance(source, NominalValue):
                if not source.elements:
                    raise TrapUB("discriminant on an empty nominal value")
                first = source.elements[0].value
                if not isinstance(first, IntValue):
                    raise TrapUB("nominal discriminant is not an integer")
                return IntValue(first.value, rvalue.result_type)
            raise TrapUB("discriminant requires a tagged value")
        if kind == "global-load":
            if rvalue.function_definition is None or rvalue.result_type is None:
                raise DecodeError("global-load rvalue lacks a definition or result type")
            entry = self.globals_model.entry(rvalue.function_definition)
            if entry.kind != "static":
                raise DecodeError("global-load requires a static module global")
            if entry.type_info.digest != rvalue.result_type.digest:
                raise TrapUB("global-load result type does not match the global declaration")
            self.events.add_global_access(entry.kind_label, address_take=False)
            return self.memory.read_global(entry)
        if kind == "global-addr":
            return self._eval_global_address(frame, rvalue)
        raise UnsupportedModel(f"rvalue kind is not modeled: {kind}")

    def _eval_global_address(self, frame: _Frame, rvalue: Rvalue) -> Any:
        if rvalue.function_definition is None or rvalue.result_type is None:
            raise DecodeError("global-address rvalue lacks a definition or result type")
        entry = self.globals_model.entry(rvalue.function_definition)
        if entry.kind != "static":
            raise DecodeError("global-address requires a static module global")
        if not entry.addressable:
            raise UnsupportedModel("address of an addressless const global is not modeled")
        self.events.add_global_access(
            entry.kind_label, address_take=True, zero_sized=entry.zero_sized
        )
        current_value = entry.value
        current_type = entry.type_info
        path: list[tuple[str, Any]] = []
        for projection in rvalue.projections:
            if projection.kind == "field":
                if not isinstance(current_value, NominalValue):
                    raise TrapUB("global field projection requires a nominal aggregate")
                matches = [
                    item
                    for item in current_value.elements
                    if item.field_key == projection.field_key
                ]
                if len(matches) != 1:
                    raise TrapUB("global field projection names a missing or ambiguous field")
                path.append(("field", projection.field_key))
                current_value = matches[0].value
            elif projection.kind == "index":
                if projection.index_local is None:
                    raise TrapUB("global index projection lacks an index local")
                index_value = self.memory.read_local_value(frame.memory, projection.index_local)
                if not isinstance(index_value, IntValue):
                    raise TrapUB("global array index requires an integer value")
                index = index_value.value
                if index < 0:
                    raise TrapUB("negative global array index")
                if not isinstance(current_value, ArrayValue):
                    raise TrapUB("global index projection requires a fixed array")
                if index >= len(current_value.elements):
                    raise TrapUB("global array index is out of bounds")
                path.append(("index", index))
                current_value = current_value.elements[index]
            else:
                raise DecodeError(f"global-address projection is not allowed: {projection.kind}")
            current_type = projection.result_type
        if (
            rvalue.result_type.kind != "reference"
            or rvalue.result_type.referent != current_type.digest
        ):
            raise TrapUB("global-address result type does not match the projected global")
        return self.memory.global_reference(entry, tuple(path))

    def _eval_arithmetic(
        self,
        op: str,
        left: int,
        right: int,
        type_info: TypeInfo,
    ) -> int:
        low, high = _int_bounds(type_info)
        bits = type_info.bits or 0
        if op == "add":
            result = left + right
        elif op == "sub":
            result = left - right
        elif op == "mul":
            result = left * right
        elif op == "pow":
            if right < 0:
                raise TrapUB("negative exponent")
            if left in (0, 1, -1):
                if left == 0 and right == 0:
                    result = 1
                elif left == 0:
                    result = 0
                elif left == 1:
                    result = 1
                else:
                    result = -1 if right % 2 else 1
            else:
                if right > bits + 1:
                    raise TrapUB("signed integer overflow (language policy OPEN)")
                result = left ** right
        elif op == "div":
            if right == 0:
                raise TrapUB("division by zero")
            if type_info.signed and left == low and right == -1:
                raise TrapUB("signed integer overflow (language policy OPEN)")
            quotient = abs(left) // abs(right)
            if (left < 0) != (right < 0):
                quotient = -quotient
            result = quotient
        elif op == "rem":
            if right == 0:
                raise TrapUB("remainder by zero")
            if type_info.signed and left == low and right == -1:
                raise TrapUB("signed integer overflow (language policy OPEN)")
            quotient = abs(left) // abs(right)
            if (left < 0) != (right < 0):
                quotient = -quotient
            result = left - quotient * right
        elif op in ("shl", "shr", "ushr"):
            if right < 0:
                raise TrapUB("negative shift count")
            if right >= bits:
                raise TrapUB("shift count exceeds integer width")
            if op == "shl":
                result = left << right
            elif op == "shr":
                result = left >> right
            else:
                mask = (1 << bits) - 1
                unsigned = left & mask
                shifted = unsigned >> right
                if type_info.signed and shifted >= (1 << (bits - 1)):
                    result = shifted - (1 << bits)
                else:
                    result = shifted
        elif op in ("and", "or", "xor"):
            mask = (1 << bits) - 1
            left_bits = left & mask
            right_bits = right & mask
            if op == "and":
                bits_result = left_bits & right_bits
            elif op == "or":
                bits_result = left_bits | right_bits
            else:
                bits_result = left_bits ^ right_bits
            if type_info.signed and bits_result >= (1 << (bits - 1)):
                result = bits_result - (1 << bits)
            else:
                result = bits_result
            return self._check_arithmetic_result(result, type_info, low, high)
        else:
            raise UnsupportedModel(f"arithmetic operator is not modeled: {op}")
        return self._check_arithmetic_result(result, type_info, low, high)

    def _check_arithmetic_result(
        self,
        result: int,
        type_info: TypeInfo,
        low: int,
        high: int,
    ) -> int:
        if not low <= result <= high:
            if type_info.signed:
                raise TrapUB("signed integer overflow (language policy OPEN)")
            raise TrapUB("unsigned integer overflow")
        return result
