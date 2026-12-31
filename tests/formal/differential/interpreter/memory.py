"""Abstract memory, shadow initialization, and borrow-tag model for Layer 3b.

Values live in abstract ``AllocationId`` slots rather than host byte addresses.
Each allocation carries:

* a shadow initialization state encoded by the UNINIT sentinel;
* a parent/child borrow tag tree with Disabled, Read, and Write permissions
  inspired by Tree Borrows, scoped to overlapping place paths;
* explicit storage live/dead tracking for locals.

The model is fail-closed: uninitialized reads, use after StorageDead, repeated
Deinitialize, fixed-array bounds violations, borrow conflicts, writes through
read-only globals, and reserved init hooks raise a typed model error.
Unsupported shapes raise UnsupportedModel so the oracle reports
``status: unknown``.
"""

from __future__ import annotations

from dataclasses import dataclass, field
from typing import Any, Callable, Optional

from .built_mir import DecodeError, Place, Projection, Span, Statement
from .type_keys import TypeInfo


class ModelError(Exception):
    """Base error for the Layer 3b reference machine."""

    def __init__(self, kind: str, message: str):
        super().__init__(f"{kind}: {message}")
        self.kind = kind
        self.message = message


class UnsupportedModel(ModelError):
    """The reference model does not define this construct; status is unknown."""

    def __init__(self, reason: str):
        super().__init__("unsupported-model", reason)


class BoundExhausted(ModelError):
    """A declared execution bound was exhausted; fail closed."""

    def __init__(self, bound: str):
        super().__init__("bound-exhausted", bound)


class TrapUB(ModelError):
    """Definite undefined behavior or trap in the reference model."""

    def __init__(self, reason: str):
        super().__init__("trap", reason)


class PanicExit(Exception):
    """Expected RFC 0046 forced-unwrap abort panic outcome."""

    def __init__(self, stderr: str):
        super().__init__(stderr)
        self.stderr = stderr


@dataclass(frozen=True)
class UninitValue:
    pass


UNINIT = UninitValue()


@dataclass(frozen=True)
class IntValue:
    value: int
    type_info: Optional[TypeInfo] = None


@dataclass(frozen=True)
class BoolValue:
    value: bool


@dataclass(frozen=True)
class UnitValue:
    pass


@dataclass(frozen=True)
class TupleValue:
    type_digest: Optional[bytes]
    elements: tuple[Any, ...]


@dataclass(frozen=True)
class ArrayValue:
    type_digest: Optional[bytes]
    elements: tuple[Any, ...]


@dataclass(frozen=True)
class FieldValue:
    field_key: bytes
    value: Any


@dataclass(frozen=True)
class NominalValue:
    definition: bytes
    type_digest: Optional[bytes]
    elements: tuple[FieldValue, ...]


@dataclass(frozen=True)
class ErrorUnionValue:
    tag: int
    payload: Any
    union_type: Optional[bytes] = None
    success_type: Optional[bytes] = None
    residual_type: Optional[bytes] = None


@dataclass(frozen=True)
class ReferenceValue:
    alloc_id: int
    tag_id: int
    path: tuple[tuple[str, Any], ...]


PathStep = tuple[str, Any]


@dataclass
class BorrowTag:
    tag_id: int
    alloc_id: int
    parent_id: Optional[int]
    kind: str  # "root", "shared", "mutable"
    path: tuple[PathStep, ...]
    refcount: int
    alive: bool = True
    is_root: bool = False


@dataclass
class Allocation:
    alloc_id: int
    owner_local: int
    live: bool = True
    value: Any = UNINIT
    root_tag_id: int = 0
    tags: dict[int, BorrowTag] = field(default_factory=dict)
    is_global: bool = False


@dataclass
class GlobalEntry:
    definition_key: bytes
    kind: str
    type_info: TypeInfo
    value: Any
    source_ordinal: int
    linkage: str
    visibility: str
    addressable: bool
    zero_sized: bool
    kind_label: str
    alloc_id: Optional[int] = None
    tag_id: Optional[int] = None
    writable: bool = False
    runtime_initialized: bool = False
    dynamic: bool = False
    declaration: Any = None


def _dynamic_type_shape(type_info: TypeInfo) -> tuple[str, bool]:
    if type_info.kind == "primitive":
        if type_info.primitive == "unit":
            return "empty-aggregate", True
        if type_info.primitive == "bool" or type_info.bits is not None:
            return "scalar", False
        raise UnsupportedModel(
            "dynamic module global primitive type is not modeled: "
            f"{type_info.primitive}"
        )
    if type_info.kind == "fixed-array":
        if type_info.length == 0:
            return "empty-aggregate", True
        return "aggregate", False
    if type_info.kind == "tuple":
        if type_info.elements is not None and not type_info.elements:
            return "empty-aggregate", True
        return "aggregate", False
    if type_info.kind in ("nominal", "union"):
        return "aggregate", False
    raise UnsupportedModel(
        f"dynamic module global type shape is not modeled: {type_info.kind}"
    )


class GlobalModel:
    """Controlled single-module module global table for RFC 0070."""

    def __init__(self, module: Any, convert_const: Callable[[Any, TypeInfo], Any]):
        self.entries: dict[bytes, GlobalEntry] = {}
        self.order: list[GlobalEntry] = []
        self.dynamic_actions: list[GlobalEntry] = []
        self.dependency_count = 0
        for index, declaration in enumerate(module.globals):
            if declaration.source_ordinal != index:
                raise DecodeError("module global source ordinals are not dense")
            if declaration.definition_key in self.entries:
                raise DecodeError("duplicate module global definition key")
            if declaration.mutability not in ("const", "mutable"):
                raise DecodeError(
                    f"module global mutability is invalid: {declaration.mutability}"
                )
            if declaration.mutability == "mutable":
                if declaration.definition_kind != "static":
                    raise DecodeError("mutable module global must be a static binding")
                if not declaration.runtime_initialized:
                    raise DecodeError("mutable static global lacks a runtime initializer")
            if declaration.definition_kind == "constant":
                if declaration.mutability != "const":
                    raise DecodeError("only immutable module globals may be constant bindings")
                addressable = False
            elif declaration.definition_kind == "static":
                addressable = True
            else:
                raise UnsupportedModel(
                    "module global definition kind is not modeled: "
                    f"{declaration.definition_kind}"
                )
            if (declaration.linkage == "internal" and declaration.visibility != "module") or (
                declaration.linkage == "external" and declaration.visibility != "external"
            ):
                raise DecodeError("module global linkage and visibility disagree")
            type_info = module.types.get(declaration.type.digest)
            if type_info is None:
                raise DecodeError("module global type is missing from the type table")
            dynamic = (
                declaration.mutability == "mutable"
                and declaration.runtime_initialized
                and declaration.constant is None
            )
            if declaration.constant is not None:
                value = convert_const(declaration.constant, type_info)
                if _contains_reference(value):
                    raise UnsupportedModel("module global constant contains a reference")
                zero_sized = _is_zero_sized_value(value)
                if zero_sized:
                    kind_label = "empty-aggregate"
                elif isinstance(value, NominalValue) or isinstance(
                    value, (TupleValue, ArrayValue, ErrorUnionValue)
                ):
                    kind_label = "aggregate"
                elif isinstance(value, (IntValue, BoolValue)):
                    kind_label = "scalar"
                else:
                    raise UnsupportedModel(
                        "module global constant value shape is not modeled"
                    )
            elif dynamic:
                kind_label, zero_sized = _dynamic_type_shape(type_info)
                value = UNINIT
            else:
                raise DecodeError("immutable module global lacks a static constant image")
            entry = GlobalEntry(
                definition_key=declaration.definition_key,
                kind=declaration.definition_kind,
                type_info=type_info,
                value=value,
                source_ordinal=declaration.source_ordinal,
                linkage=declaration.linkage,
                visibility=declaration.visibility,
                addressable=addressable,
                zero_sized=zero_sized,
                kind_label=kind_label,
                writable=declaration.mutability == "mutable",
                runtime_initialized=declaration.runtime_initialized,
                dynamic=dynamic,
                declaration=declaration,
            )
            self.entries[declaration.definition_key] = entry
            self.order.append(entry)
        dependencies: dict[bytes, tuple[bytes, ...]] = {}
        for declaration in module.globals:
            dependency_keys: list[bytes] = []
            for dependency in declaration.dependencies:
                if len(dependency.digest) != 32:
                    raise DecodeError("module global dependency digest is not 32 bytes")
                if dependency.definition == declaration.definition_key:
                    raise DecodeError("module global dependency references itself")
                if dependency.definition not in self.entries:
                    raise UnsupportedModel(
                        "module global constant dependencies outside the module are not modeled"
                    )
                dependency_keys.append(dependency.definition)
                self.dependency_count += 1
            dependencies[declaration.definition_key] = tuple(dependency_keys)
        visit_state: dict[bytes, int] = {}

        def validate_acyclic(definition_key: bytes) -> None:
            state = visit_state.get(definition_key, 0)
            if state == 2:
                return
            if state == 1:
                raise DecodeError("module global constant dependency cycle")
            visit_state[definition_key] = 1
            for dependency_key in dependencies.get(definition_key, ()):
                validate_acyclic(dependency_key)
            visit_state[definition_key] = 2

        for definition_key in sorted(dependencies):
            validate_acyclic(definition_key)
        self._validate_runtime_initializers()

    def _validate_runtime_initializers(self) -> None:
        for entry in self.order:
            declaration = entry.declaration
            if not declaration.runtime_initialized:
                continue
            operations = declaration.runtime_operations
            if len(operations) < 2 or operations[-1].kind != "global-store":
                raise DecodeError("runtime initializer lacks a terminal global store")
            for operation in operations[:-1]:
                if operation.kind == "global-load":
                    target = self.entries.get(operation.definition)
                    if target is None:
                        raise UnsupportedModel(
                            "cross-module runtime initializer global-load is not modeled"
                        )
                    if not target.writable or target.kind != "static":
                        raise DecodeError(
                            "runtime global-load target is not a mutable static binding"
                        )
                    if operation.type.digest != target.type_info.digest:
                        raise DecodeError(
                            "runtime global-load type disagrees with target declaration"
                        )
                    if target.source_ordinal >= declaration.source_ordinal:
                        raise DecodeError(
                            "runtime global-load target does not precede its binding"
                        )
            for dependency_key in declaration.runtime_dependencies:
                dependency = self.entries.get(dependency_key)
                if dependency is None:
                    raise UnsupportedModel(
                        "cross-module runtime initializer dependency is not modeled"
                    )
                if (
                    dependency.runtime_initialized
                    and dependency.source_ordinal >= declaration.source_ordinal
                ):
                    raise DecodeError(
                        "runtime initializer dependency does not precede its binding"
                    )
            if not entry.dynamic:
                continue
            self.dynamic_actions.append(entry)
        self.dynamic_actions.sort(key=lambda item: item.source_ordinal)

    def entry(self, definition_key: bytes) -> GlobalEntry:
        entry = self.entries.get(definition_key)
        if entry is None:
            raise DecodeError("global operation names an undeclared module global")
        return entry


def _is_zero_sized_value(value: Any) -> bool:
    if isinstance(value, UnitValue):
        return True
    if isinstance(value, NominalValue):
        return not value.elements
    if isinstance(value, (TupleValue, ArrayValue)):
        return not value.elements
    return False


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


@dataclass
class FrameMemory:
    function: Any
    local_allocs: dict[int, int] = field(default_factory=dict)
    local_live: dict[int, bool] = field(default_factory=dict)


@dataclass
class ResolvedPlace:
    alloc_id: int
    tag_id: int
    path: tuple[PathStep, ...]
    type_info: TypeInfo


class GlobalInitHooks:
    """Fail-closed hooks for reserved module initialization and runtime symbols.

    Read-only module bindings are modeled through GlobalModel rvalues. Any
    module initializer function, external zom.global symbol call, or
    multi-module input still fails closed.
    """

    def check_external_symbol(self, symbol: str) -> None:
        if symbol.startswith("zom.global."):
            raise UnsupportedModel(f"RFC 0070 global symbol is not modeled: {symbol}")
        if symbol.startswith("zom.module.init"):
            raise UnsupportedModel(f"RFC 0070 module initializer symbol is not modeled: {symbol}")
        if symbol.startswith("zom."):
            raise UnsupportedModel(f"reserved runtime global symbol is not modeled: {symbol}")

    def check_module_initializer(self, owner_key: bytes) -> None:
        raise UnsupportedModel("RFC 0070 module initializer function is not modeled")

    def check_multi_module(self) -> None:
        raise UnsupportedModel("multi-module Built MIR input is not modeled")


def _type_digest(type_info: Optional[TypeInfo]) -> Optional[bytes]:
    return type_info.digest if type_info is not None else None


def _expect_int(value: Any, purpose: str) -> int:
    if not isinstance(value, IntValue):
        raise TrapUB(f"{purpose} requires an integer value")
    return value.value


class Memory:
    """Abstract allocation table with Tree-Borrows-inspired tag permissions."""

    def __init__(
        self,
        max_allocations: int,
        hooks: Optional[GlobalInitHooks] = None,
        globals_model: Optional[GlobalModel] = None,
    ):
        self.max_allocations = max_allocations
        self.hooks = hooks or GlobalInitHooks()
        self.allocations: dict[int, Allocation] = {}
        self.explicit_deinit: set[tuple[int, tuple[PathStep, ...]]] = set()
        self.next_alloc_id = 1
        self.next_tag_id = 1
        self.total_allocations = 0
        if globals_model is not None:
            for entry in globals_model.order:
                if not entry.addressable:
                    continue
                allocation = self._new_allocation(
                    owner_local=0,
                    value=entry.value,
                    root_kind="mutable" if entry.writable else "readonly",
                    is_global=True,
                )
                entry.alloc_id = allocation.alloc_id
                entry.tag_id = allocation.root_tag_id

    # ------------------------------------------------------------------
    # Allocation and tag lifecycle
    # ------------------------------------------------------------------
    def _new_allocation(
        self,
        owner_local: int,
        value: Any,
        root_kind: str = "mutable",
        is_global: bool = False,
    ) -> Allocation:
        if self.total_allocations >= self.max_allocations:
            raise BoundExhausted("allocation-limit")
        alloc_id = self.next_alloc_id
        self.next_alloc_id += 1
        root_tag_id = self.next_tag_id
        self.next_tag_id += 1
        allocation = Allocation(
            alloc_id=alloc_id,
            owner_local=owner_local,
            value=value,
            is_global=is_global,
        )
        allocation.root_tag_id = root_tag_id
        allocation.tags[root_tag_id] = BorrowTag(
            tag_id=root_tag_id,
            alloc_id=alloc_id,
            parent_id=None,
            kind=root_kind,
            path=(),
            refcount=1,
            alive=True,
            is_root=True,
        )
        self.allocations[alloc_id] = allocation
        self.total_allocations += 1
        return allocation

    def _allocation_for(self, frame: FrameMemory, local_id: int) -> Allocation:
        if not frame.local_live.get(local_id, False):
            raise TrapUB(f"use-after-storage-dead for local l{local_id}")
        alloc_id = frame.local_allocs.get(local_id)
        if alloc_id is None:
            raise TrapUB(f"inactive storage for local l{local_id}")
        allocation = self.allocations.get(alloc_id)
        if allocation is None or not allocation.live:
            raise TrapUB(f"use-after-storage-dead for local l{local_id}")
        return allocation

    def initialize_frame(
        self,
        frame: FrameMemory,
        parameters: list[Any],
        values: list[Any],
    ) -> None:
        if len(parameters) != len(values):
            raise TrapUB("call argument count does not match parameter count")
        for parameter, value in zip(parameters, values):
            if parameter.id in frame.local_live:
                raise TrapUB(f"duplicate parameter l{parameter.id}")
            if not _is_initialized(value):
                raise TrapUB("parameter argument is uninitialized")
            allocation = self._new_allocation(parameter.id, value)
            frame.local_allocs[parameter.id] = allocation.alloc_id
            frame.local_live[parameter.id] = True

    def storage_live(self, frame: FrameMemory, local_id: int) -> None:
        if frame.local_live.get(local_id, False):
            raise TrapUB(f"duplicate StorageLive for l{local_id}")
        previous = frame.local_allocs.get(local_id)
        if previous is not None:
            prior = self.allocations.get(previous)
            if prior is not None and prior.live:
                raise TrapUB(f"StorageLive over live storage for l{local_id}")
        allocation = self._new_allocation(local_id, UNINIT)
        frame.local_allocs[local_id] = allocation.alloc_id
        frame.local_live[local_id] = True

    def storage_dead(self, frame: FrameMemory, local_id: int) -> None:
        if not frame.local_live.get(local_id, False):
            raise TrapUB(f"StorageDead without live storage for l{local_id}")
        allocation = self._allocation_for(frame, local_id)
        self.release_value(allocation.value)
        allocation.value = UNINIT
        allocation.live = False
        frame.local_live[local_id] = False

    def release_frame(self, frame: FrameMemory) -> None:
        for local_id, alloc_id in list(frame.local_allocs.items()):
            allocation = self.allocations.get(alloc_id)
            if allocation is not None and allocation.live:
                self.release_value(allocation.value)
                allocation.value = UNINIT
                allocation.live = False
            frame.local_live[local_id] = False

    def release_all(self) -> None:
        for frame_alloc in list(self.allocations.values()):
            if frame_alloc.live and not frame_alloc.is_global:
                self.release_value(frame_alloc.value)
                frame_alloc.value = UNINIT
                frame_alloc.live = False

    # ------------------------------------------------------------------
    # Value ownership for references
    # ------------------------------------------------------------------
    def _tag(self, allocation: Allocation, tag_id: int) -> Optional[BorrowTag]:
        return allocation.tags.get(tag_id)

    def retain_value(self, value: Any) -> None:
        if isinstance(value, ReferenceValue):
            allocation = self.allocations.get(value.alloc_id)
            if allocation is None:
                raise TrapUB("reference retains a missing allocation")
            tag = self._tag(allocation, value.tag_id)
            if tag is None or not tag.alive or (not tag.is_root and tag.refcount <= 0):
                raise TrapUB("reference retains an inactive borrow tag")
            tag.refcount += 1
        elif isinstance(value, (TupleValue, ArrayValue)):
            for element in value.elements:
                self.retain_value(element)
        elif isinstance(value, NominalValue):
            for field_value in value.elements:
                self.retain_value(field_value.value)
        elif isinstance(value, ErrorUnionValue):
            self.retain_value(value.payload)

    def release_value(self, value: Any) -> None:
        if value is UNINIT or value is None:
            return
        if isinstance(value, ReferenceValue):
            allocation = self.allocations.get(value.alloc_id)
            if allocation is None:
                return
            tag = self._tag(allocation, value.tag_id)
            if tag is None or tag.is_root:
                return
            if tag.refcount > 0:
                tag.refcount -= 1
            if tag.refcount == 0:
                tag.alive = False
        elif isinstance(value, (TupleValue, ArrayValue)):
            for element in value.elements:
                self.release_value(element)
        elif isinstance(value, NominalValue):
            for field_value in value.elements:
                self.release_value(field_value.value)
        elif isinstance(value, ErrorUnionValue):
            self.release_value(value.payload)

    def copy_value(self, value: Any) -> Any:
        self.retain_value(value)
        return value

    # ------------------------------------------------------------------
    # Place resolution and access
    # ------------------------------------------------------------------
    def _get_raw_at_path(self, allocation: Allocation, path: tuple[PathStep, ...]) -> Any:
        current = allocation.value
        for kind, payload in path:
            if current is UNINIT:
                return UNINIT
            if kind == "field":
                if not isinstance(current, NominalValue):
                    raise TrapUB("field projection requires a nominal aggregate")
                matches = [item for item in current.elements if item.field_key == payload]
                if len(matches) == 0:
                    raise TrapUB("field projection names a missing field")
                if len(matches) > 1:
                    raise TrapUB("field projection is ambiguous")
                current = matches[0].value
            elif kind == "positional":
                if not isinstance(current, (NominalValue, TupleValue)):
                    raise TrapUB("positional projection requires an aggregate")
                index = payload
                if not isinstance(index, int) or index < 0:
                    raise TrapUB("invalid positional projection index")
                if isinstance(current, NominalValue):
                    if index >= len(current.elements):
                        raise TrapUB("positional projection is out of bounds")
                    current = current.elements[index].value
                else:
                    if index >= len(current.elements):
                        raise TrapUB("positional projection is out of bounds")
                    current = current.elements[index]
            elif kind == "index":
                if not isinstance(current, ArrayValue):
                    raise TrapUB("index projection requires a fixed array")
                index = payload
                if not isinstance(index, int) or index < 0 or index >= len(current.elements):
                    raise TrapUB("array index is out of bounds")
                current = current.elements[index]
            else:
                raise UnsupportedModel(f"unsupported place projection: {kind}")
        return current

    def _set_at_path(
        self,
        current: Any,
        path: tuple[PathStep, ...],
        new_value: Any,
        initialization: str,
    ) -> Any:
        if not path:
            if initialization == "initialize" and current is not UNINIT:
                raise TrapUB("initialize assignment to an initialized place")
            if initialization == "overwrite" and current is not UNINIT:
                self.release_value(current)
            return new_value
        if current is UNINIT:
            raise TrapUB("projected assignment into uninitialized storage")
        kind, payload = path[0]
        rest = path[1:]
        if kind == "field":
            if not isinstance(current, NominalValue):
                raise TrapUB("field assignment requires a nominal aggregate")
            indexes = [
                index
                for index, item in enumerate(current.elements)
                if item.field_key == payload
            ]
            if len(indexes) != 1:
                raise TrapUB("field assignment names a missing or ambiguous field")
            index = indexes[0]
            old_field = current.elements[index]
            updated = self._set_at_path(old_field.value, rest, new_value, initialization)
            elements = list(current.elements)
            elements[index] = FieldValue(old_field.field_key, updated)
            return NominalValue(current.definition, current.type_digest, tuple(elements))
        if kind == "positional":
            if not isinstance(current, (NominalValue, TupleValue)):
                raise TrapUB("positional assignment requires an aggregate")
            if not isinstance(payload, int) or payload < 0:
                raise TrapUB("invalid positional assignment index")
            if isinstance(current, NominalValue):
                if payload >= len(current.elements):
                    raise TrapUB("positional assignment index is out of bounds")
                old_field = current.elements[payload]
                updated = self._set_at_path(old_field.value, rest, new_value, initialization)
                elements = list(current.elements)
                elements[payload] = FieldValue(old_field.field_key, updated)
                return NominalValue(current.definition, current.type_digest, tuple(elements))
            if payload >= len(current.elements):
                raise TrapUB("positional assignment index is out of bounds")
            elements = list(current.elements)
            elements[payload] = self._set_at_path(elements[payload], rest, new_value, initialization)
            return TupleValue(current.type_digest, tuple(elements))
        if kind == "index":
            if not isinstance(current, ArrayValue):
                raise TrapUB("index assignment requires a fixed array")
            if not isinstance(payload, int) or payload < 0 or payload >= len(current.elements):
                raise TrapUB("array assignment index is out of bounds")
            elements = list(current.elements)
            elements[payload] = self._set_at_path(
                elements[payload], rest, new_value, initialization
            )
            return ArrayValue(current.type_digest, tuple(elements))
        raise UnsupportedModel(f"unsupported place projection assignment: {kind}")

    def _tags_overlap(self, left: tuple[PathStep, ...], right: tuple[PathStep, ...]) -> bool:
        for left_step, right_step in zip(left, right):
            if left_step[0] != right_step[0]:
                return True
            if left_step[0] == "field":
                if left_step[1] != right_step[1]:
                    return False
            else:
                if left_step[1] != right_step[1]:
                    return False
        return True

    def _is_descendant(self, allocation: Allocation, candidate: BorrowTag, ancestor_id: int) -> bool:
        current = candidate
        seen = set()
        while current.parent_id is not None:
            if current.parent_id == ancestor_id:
                return True
            if current.parent_id in seen:
                raise TrapUB("borrow tag parent cycle")
            seen.add(current.parent_id)
            parent = allocation.tags.get(current.parent_id)
            if parent is None:
                return False
            current = parent
        return candidate.tag_id == ancestor_id

    def _tag_active(self, tag: BorrowTag) -> bool:
        if not tag.alive:
            return False
        if tag.is_root:
            return True
        return tag.refcount > 0

    def permission(self, allocation: Allocation, tag_id: int, access_path: tuple[PathStep, ...]) -> str:
        tag = allocation.tags.get(tag_id)
        if tag is None or not self._tag_active(tag):
            return "disabled"
        active = [
            item
            for item in allocation.tags.values()
            if self._tag_active(item) and self._tags_overlap(item.path, access_path)
        ]
        if tag not in active:
            return "disabled"
        descendants = [
            item
            for item in active
            if item.tag_id != tag_id and self._is_descendant(allocation, item, tag_id)
        ]
        if tag.kind == "readonly":
            if any(item.kind == "mutable" for item in descendants):
                return "disabled"
            return "read"
        if any(item.kind == "mutable" for item in descendants):
            return "disabled"
        if tag.kind == "root" or tag.kind == "mutable":
            if any(item.kind == "shared" for item in descendants):
                return "read"
            return "write"
        # Shared tag: deny if any active overlapping mutable tag exists outside
        # this tag's ancestry/descendants.
        for item in active:
            if item.tag_id == tag_id:
                continue
            if item.kind == "mutable" and not self._is_descendant(allocation, tag, item.tag_id):
                return "disabled"
        return "read"

    def _check_access(
        self,
        allocation: Allocation,
        tag_id: int,
        path: tuple[PathStep, ...],
        mode: str,
    ) -> None:
        permission = self.permission(allocation, tag_id, path)
        if permission == "disabled":
            raise TrapUB("borrow conflict: access through disabled tag")
        if mode == "write" and permission != "write":
            raise TrapUB("borrow conflict: write through read-only tag")

    def resolve_place(
        self,
        frame: FrameMemory,
        place: Place,
        mode: str = "read",
        check_permission: bool = True,
    ) -> ResolvedPlace:
        allocation = self._allocation_for(frame, place.local)
        alloc_id = allocation.alloc_id
        tag_id = allocation.root_tag_id
        path: tuple[PathStep, ...] = ()
        for projection in place.projections:
            if projection.kind == "dereference":
                self._check_access(allocation, tag_id, path, "read")
                reference = self._get_raw_at_path(allocation, path)
                if reference is UNINIT:
                    raise TrapUB("dereference of uninitialized reference")
                if not isinstance(reference, ReferenceValue):
                    raise TrapUB("dereference projection requires a reference value")
                target = self.allocations.get(reference.alloc_id)
                if target is None or not target.live:
                    raise TrapUB("use-after-storage-dead through dangling reference")
                alloc_id = reference.alloc_id
                tag_id = reference.tag_id
                path = reference.path
                allocation = target
                continue
            if projection.kind == "field":
                path = path + (("field", projection.field_key),)
            elif projection.kind == "positional-field":
                if projection.index is None:
                    raise TrapUB("positional field projection lacks an index")
                path = path + (("positional", projection.index),)
            elif projection.kind == "index":
                if projection.index_local is None:
                    raise TrapUB("index projection lacks an index local")
                index_value = self._read_local_raw(frame, projection.index_local)
                index = _expect_int(index_value, "array index")
                if index < 0:
                    raise TrapUB("negative array index")
                current = self._get_raw_at_path(allocation, path)
                if current is UNINIT:
                    raise TrapUB("uninitialized array read")
                if not isinstance(current, ArrayValue):
                    raise TrapUB("index projection requires a fixed array")
                if index >= len(current.elements):
                    raise TrapUB("array index is out of bounds")
                path = path + (("index", index),)
            elif projection.kind in ("downcast", "subslice"):
                raise UnsupportedModel(f"unsupported place projection: {projection.kind}")
            else:
                raise UnsupportedModel(f"unsupported place projection: {projection.kind}")
        if check_permission:
            self._check_access(allocation, tag_id, path, mode)
        return ResolvedPlace(
            alloc_id=alloc_id,
            tag_id=tag_id,
            path=path,
            type_info=place.result_type,
        )

    def read_local_value(self, frame: FrameMemory, local_id: int) -> Any:
        return self._read_local_raw(frame, local_id)

    def read_global(self, entry: GlobalEntry) -> Any:
        if not entry.addressable:
            if entry.value is UNINIT:
                raise TrapUB("read of uninitialized module global")
            return self.copy_value(entry.value)
        allocation = self.allocations.get(entry.alloc_id)
        if allocation is None or not allocation.live:
            raise TrapUB("module global storage is unavailable")
        if allocation.value is UNINIT:
            raise TrapUB("read of uninitialized module global")
        self._check_access(allocation, entry.tag_id or 0, (), "read")
        return self.copy_value(allocation.value)

    def store_global(
        self,
        entry: GlobalEntry,
        value: Any,
        initialization: str = "initialize",
    ) -> None:
        if not entry.writable:
            raise TrapUB("write to read-only module global")
        if value is UNINIT or not _is_initialized(value):
            raise TrapUB("module global store value is uninitialized")
        allocation = self.allocations.get(entry.alloc_id)
        if allocation is None or not allocation.live:
            raise TrapUB("module global storage is unavailable")
        self._check_access(allocation, entry.tag_id or 0, (), "write")
        if initialization == "initialize" and allocation.value is not UNINIT:
            raise TrapUB("initialize store to an initialized module global")
        if initialization == "overwrite" and allocation.value is not UNINIT:
            self.release_value(allocation.value)
        allocation.value = value
        entry.value = value

    def global_reference(
        self,
        entry: GlobalEntry,
        path: tuple[PathStep, ...],
    ) -> ReferenceValue:
        allocation = self.allocations.get(entry.alloc_id)
        if allocation is None or not allocation.live:
            raise TrapUB("module global storage is unavailable")
        if allocation.value is UNINIT:
            raise TrapUB("reference to uninitialized module global")
        self._check_access(allocation, entry.tag_id or 0, path, "read")
        return ReferenceValue(entry.alloc_id or 0, entry.tag_id or 0, path)

    def _read_local_raw(self, frame: FrameMemory, local_id: int) -> Any:
        allocation = self._allocation_for(frame, local_id)
        self._check_access(
            allocation, allocation.root_tag_id, (), "read"
        )
        value = allocation.value
        if not _is_initialized(value):
            raise TrapUB(f"read of uninitialized local l{local_id}")
        return value

    def _get_resolved_raw(self, resolved: ResolvedPlace) -> Any:
        allocation = self.allocations.get(resolved.alloc_id)
        if allocation is None or not allocation.live:
            raise TrapUB("use-after-storage-dead through resolved place")
        return self._get_raw_at_path(allocation, resolved.path)

    def read_resolved(self, resolved: ResolvedPlace) -> Any:
        allocation = self.allocations.get(resolved.alloc_id)
        if allocation is None or not allocation.live:
            raise TrapUB("use-after-storage-dead through resolved place")
        self._check_access(allocation, resolved.tag_id, resolved.path, "read")
        value = self._get_raw_at_path(allocation, resolved.path)
        if value is UNINIT or not _is_initialized(value):
            raise TrapUB("read of uninitialized place")
        return value

    def read_place(self, frame: FrameMemory, place: Place) -> Any:
        resolved = self.resolve_place(frame, place, mode="read")
        return self.read_resolved(resolved)

    def take_place(self, frame: FrameMemory, place: Place) -> Any:
        resolved = self.resolve_place(frame, place, mode="write")
        allocation = self.allocations.get(resolved.alloc_id)
        if allocation is None or not allocation.live:
            raise TrapUB("use-after-storage-dead through resolved place")
        self._check_access(allocation, resolved.tag_id, resolved.path, "write")
        value = self._get_raw_at_path(allocation, resolved.path)
        if value is UNINIT or not _is_initialized(value):
            raise TrapUB("move from uninitialized place")
        if not resolved.path:
            allocation.value = UNINIT
        else:
            allocation.value = self._replace_with_uninit(allocation.value, resolved.path, release=False)
        return value

    def write_place(
        self,
        frame: FrameMemory,
        place: Place,
        value: Any,
        initialization: str,
    ) -> None:
        if value is UNINIT:
            raise TrapUB("assignment stores an uninitialized value")
        resolved = self.resolve_place(frame, place, mode="write")
        allocation = self.allocations.get(resolved.alloc_id)
        if allocation is None or not allocation.live:
            raise TrapUB("use-after-storage-dead through resolved place")
        self._check_access(allocation, resolved.tag_id, resolved.path, "write")
        self._clear_explicit_deinit(resolved.alloc_id, resolved.path)
        if not resolved.path:
            old = allocation.value
            if initialization == "initialize" and old is not UNINIT:
                raise TrapUB("initialize assignment to an initialized place")
            if initialization == "overwrite" and old is not UNINIT:
                self.release_value(old)
            allocation.value = value
            return
        old_root = allocation.value
        allocation.value = self._set_at_path(old_root, resolved.path, value, initialization)

    def deinitialize_place(self, frame: FrameMemory, place: Place) -> None:
        resolved = self.resolve_place(frame, place, mode="write")
        allocation = self.allocations.get(resolved.alloc_id)
        if allocation is None or not allocation.live:
            raise TrapUB("use-after-storage-dead through resolved place")
        self._check_access(allocation, resolved.tag_id, resolved.path, "write")
        key = (resolved.alloc_id, resolved.path)
        current = self._get_raw_at_path(allocation, resolved.path)
        if current is UNINIT:
            # Unconditional drop glue skips storage that was never initialized.
            # A second Deinitialize of the same still-uninitialized place is a
            # repeated Deinitialize and fails closed.
            if key in self.explicit_deinit:
                raise TrapUB("repeated Deinitialize")
            self.explicit_deinit.add(key)
            return
        if not resolved.path:
            self.release_value(allocation.value)
            allocation.value = UNINIT
            self.explicit_deinit.add(key)
            return
        allocation.value = self._replace_with_uninit(allocation.value, resolved.path)
        self.explicit_deinit.add(key)

    def _clear_explicit_deinit(self, alloc_id: int, path: tuple[PathStep, ...]) -> None:
        self.explicit_deinit = {
            key
            for key in self.explicit_deinit
            if key[0] != alloc_id or not self._tags_overlap(key[1], path)
        }

    def _replace_with_uninit(
        self, current: Any, path: tuple[PathStep, ...], release: bool = True
    ) -> Any:
        if len(path) == 1:
            kind, payload = path[0]
            if kind == "field":
                if not isinstance(current, NominalValue):
                    raise TrapUB("repeated Deinitialize on non-nominal place")
                elements = list(current.elements)
                indexes = [
                    index
                    for index, item in enumerate(elements)
                    if item.field_key == payload
                ]
                if len(indexes) != 1:
                    raise TrapUB("Deinitialize field is missing or ambiguous")
                index = indexes[0]
                if release:
                    self.release_value(elements[index].value)
                elements[index] = FieldValue(elements[index].field_key, UNINIT)
                return NominalValue(current.definition, current.type_digest, tuple(elements))
            if kind == "positional":
                if not isinstance(current, (NominalValue, TupleValue)):
                    raise TrapUB("repeated Deinitialize on non-aggregate place")
                if not isinstance(payload, int) or payload < 0:
                    raise TrapUB("invalid Deinitialize index")
                if isinstance(current, NominalValue):
                    if payload >= len(current.elements):
                        raise TrapUB("Deinitialize index out of bounds")
                    elements = list(current.elements)
                    if release:
                        self.release_value(elements[payload].value)
                    elements[payload] = FieldValue(elements[payload].field_key, UNINIT)
                    return NominalValue(current.definition, current.type_digest, tuple(elements))
                if payload >= len(current.elements):
                    raise TrapUB("Deinitialize index out of bounds")
                elements = list(current.elements)
                if release:
                    self.release_value(elements[payload])
                elements[payload] = UNINIT
                return TupleValue(current.type_digest, tuple(elements))
            if kind == "index":
                if not isinstance(current, ArrayValue):
                    raise TrapUB("repeated Deinitialize on non-array place")
                if not isinstance(payload, int) or payload < 0 or payload >= len(current.elements):
                    raise TrapUB("Deinitialize index out of bounds")
                elements = list(current.elements)
                if release:
                    self.release_value(elements[payload])
                elements[payload] = UNINIT
                return ArrayValue(current.type_digest, tuple(elements))
            raise UnsupportedModel(f"unsupported Deinitialize projection: {kind}")
        if current is UNINIT:
            raise TrapUB("repeated Deinitialize of uninitialized container")
        kind, payload = path[0]
        rest = path[1:]
        if kind == "field":
            if not isinstance(current, NominalValue):
                raise TrapUB("repeated Deinitialize on non-nominal place")
            indexes = [
                index
                for index, item in enumerate(current.elements)
                if item.field_key == payload
            ]
            if len(indexes) != 1:
                raise TrapUB("Deinitialize field is missing or ambiguous")
            index = indexes[0]
            elements = list(current.elements)
            updated = self._replace_with_uninit(elements[index].value, rest, release=release)
            elements[index] = FieldValue(elements[index].field_key, updated)
            return NominalValue(current.definition, current.type_digest, tuple(elements))
        if kind == "positional":
            if not isinstance(current, (NominalValue, TupleValue)):
                raise TrapUB("repeated Deinitialize on non-aggregate place")
            if not isinstance(payload, int) or payload < 0:
                raise TrapUB("invalid Deinitialize index")
            if isinstance(current, NominalValue):
                if payload >= len(current.elements):
                    raise TrapUB("Deinitialize index out of bounds")
                elements = list(current.elements)
                updated = self._replace_with_uninit(elements[payload].value, rest, release=release)
                elements[payload] = FieldValue(elements[payload].field_key, updated)
                return NominalValue(current.definition, current.type_digest, tuple(elements))
            if payload >= len(current.elements):
                raise TrapUB("Deinitialize index out of bounds")
            elements = list(current.elements)
            elements[payload] = self._replace_with_uninit(elements[payload], rest, release=release)
            return TupleValue(current.type_digest, tuple(elements))
        if kind == "index":
            if not isinstance(current, ArrayValue):
                raise TrapUB("repeated Deinitialize on non-array place")
            if not isinstance(payload, int) or payload < 0 or payload >= len(current.elements):
                raise TrapUB("Deinitialize index out of bounds")
            elements = list(current.elements)
            elements[payload] = self._replace_with_uninit(elements[payload], rest, release=release)
            return ArrayValue(current.type_digest, tuple(elements))
        raise UnsupportedModel(f"unsupported Deinitialize projection: {kind}")

    def borrow_create(
        self,
        frame: FrameMemory,
        destination: Place,
        source: Place,
        kind: str,
    ) -> None:
        source_resolved = self.resolve_place(frame, source, mode="read")
        source_allocation = self.allocations.get(source_resolved.alloc_id)
        if source_allocation is None or not source_allocation.live:
            raise TrapUB("borrow of dead storage")
        source_value = self._get_raw_at_path(source_allocation, source_resolved.path)
        if source_value is UNINIT or not _is_initialized(source_value):
            raise TrapUB("borrow of uninitialized place")
        parent_tag = source_allocation.tags.get(source_resolved.tag_id)
        if parent_tag is None or not self._tag_active(parent_tag):
            raise TrapUB("borrow from an inactive tag")
        parent_permission = self.permission(
            source_allocation, source_resolved.tag_id, source_resolved.path
        )
        if kind == "shared":
            if parent_permission not in ("read", "write"):
                raise TrapUB("borrow conflict while creating a shared borrow")
            child_kind = "shared"
        elif kind == "mutable":
            if parent_tag.kind == "readonly":
                raise TrapUB("borrow conflict: mutable borrow of read-only storage")
            if parent_permission != "write" or parent_tag.kind not in ("root", "mutable"):
                raise TrapUB("borrow conflict while creating a mutable borrow")
            child_kind = "mutable"
        else:
            raise UnsupportedModel(f"unsupported borrow kind: {kind}")
        tag_id = self.next_tag_id
        self.next_tag_id += 1
        source_allocation.tags[tag_id] = BorrowTag(
            tag_id=tag_id,
            alloc_id=source_allocation.alloc_id,
            parent_id=parent_tag.tag_id,
            kind=child_kind,
            path=source_resolved.path,
            refcount=1,
            alive=True,
            is_root=False,
        )
        reference = ReferenceValue(
            alloc_id=source_allocation.alloc_id,
            tag_id=tag_id,
            path=source_resolved.path,
        )
        self.write_place(frame, destination, reference, "initialize")


def _is_initialized(value: Any) -> bool:
    if value is UNINIT:
        return False
    if isinstance(value, (TupleValue, ArrayValue)):
        return all(_is_initialized(element) for element in value.elements)
    if isinstance(value, NominalValue):
        return all(_is_initialized(item.value) for item in value.elements)
    if isinstance(value, ErrorUnionValue):
        return _is_initialized(value.payload)
    return True
