"""Execution trace events, coverage collection hooks, and panic record model."""

from __future__ import annotations

from dataclasses import dataclass, field
from typing import Optional

from .built_mir import Span


@dataclass
class Outcome:
    """One observable process outcome shared by interpreter and native runs."""

    exited: bool
    exit_code: Optional[int]
    signal: Optional[int]
    stdout: str
    stderr: str

    def to_dict(self) -> dict:
        return {
            "exited": self.exited,
            "exit_code": self.exit_code,
            "signal": self.signal,
            "stdout": self.stdout,
            "stderr": self.stderr,
        }

    def comparable(self) -> tuple:
        return (self.exited, self.exit_code, self.signal, self.stdout, self.stderr)


@dataclass
class TraceEvents:
    """Deterministic event record used to validate anti-vacuity contracts."""

    blocks: set[str] = field(default_factory=set)
    edges: set[str] = field(default_factory=set)
    opcodes: set[str] = field(default_factory=set)
    projections: set[str] = field(default_factory=set)
    calls: set[str] = field(default_factory=set)
    statements: set[str] = field(default_factory=set)
    rvalues: set[str] = field(default_factory=set)
    terminators: set[str] = field(default_factory=set)
    panics: set[str] = field(default_factory=set)
    global_kinds: set[str] = field(default_factory=set)
    runtime_operations: set[str] = field(default_factory=set)
    deinitialize_count: int = 0
    global_dependency_count: int = 0
    global_load_count: int = 0
    global_address_count: int = 0
    zero_sized_global_address_count: int = 0
    initialization_action_count: int = 0
    global_store_count: int = 0
    steps: int = 0

    def add_block(self, function_name: str, block_id: int) -> None:
        self.blocks.add(f"{function_name}:bb{block_id}")

    def add_edge(self, function_name: str, source: int, target: int) -> None:
        self.edges.add(f"{function_name}:bb{source}->bb{target}")

    def add_opcode(self, opcode: str) -> None:
        self.opcodes.add(opcode)

    def add_projection(self, projection: str) -> None:
        self.projections.add(projection)

    def add_call(self, name: str) -> None:
        self.calls.add(name)

    def add_statement(self, kind: str) -> None:
        self.statements.add(kind)
        if kind == "deinitialize":
            self.deinitialize_count += 1

    def add_rvalue(self, kind: str) -> None:
        self.rvalues.add(kind)

    def add_terminator(self, kind: str) -> None:
        self.terminators.add(kind)

    def add_panic(self, kind: str) -> None:
        self.panics.add(kind)

    def add_global_access(
        self,
        kind_label: str,
        address_take: bool = False,
        zero_sized: bool = False,
    ) -> None:
        self.global_kinds.add(kind_label)
        if address_take:
            self.global_address_count += 1
            if zero_sized:
                self.zero_sized_global_address_count += 1
        else:
            self.global_load_count += 1

    def add_initialization_action(self, kind_label: str) -> None:
        self.initialization_action_count += 1
        self.global_kinds.add(kind_label)

    def add_runtime_operation(self, kind: str) -> None:
        self.runtime_operations.add(kind)

    def add_global_store(self, kind_label: str) -> None:
        self.global_store_count += 1
        self.global_kinds.add(kind_label)

    def snapshot(self) -> dict:
        return {
            "steps": self.steps,
            "deinitialize_count": self.deinitialize_count,
            "global_load_count": self.global_load_count,
            "global_address_count": self.global_address_count,
            "zero_sized_global_address_count": self.zero_sized_global_address_count,
            "initialization_action_count": self.initialization_action_count,
            "global_store_count": self.global_store_count,
            "runtime_operations": sorted(self.runtime_operations),
            "global_kinds": sorted(self.global_kinds),
            "global_dependency_count": self.global_dependency_count,
            "blocks": sorted(self.blocks),
            "edges": sorted(self.edges),
            "opcodes": sorted(self.opcodes),
            "projections": sorted(self.projections),
            "calls": sorted(self.calls),
            "statements": sorted(self.statements),
            "rvalues": sorted(self.rvalues),
            "terminators": sorted(self.terminators),
            "panics": sorted(self.panics),
        }


def line_and_column(source: bytes, offset: int) -> tuple[int, int]:
    if offset < 0 or offset > len(source):
        raise ValueError("panic span offset is outside the source text")
    line = source.count(b"\n", 0, offset) + 1
    previous_newline = source.rfind(b"\n", 0, offset)
    column = offset - previous_newline
    return line, column


def format_forced_unwrap_panic(span: Span, source: bytes) -> str:
    """Render the exact RFC 0046 forced-unwrap abort record."""

    line, column = line_and_column(source, span.start)
    filename = span.filename if span.filename else "<unknown>"
    return (
        f"zom: panic: forced-unwrap: {filename}:{line}:{column}: "
        f"residual = <panic payload unavailable>\n"
    )
