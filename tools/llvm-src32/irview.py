"""A cached view of an llvmlite module for the backend.

llvmlite is slow in the two ways the backend uses it most. Printing one value
(`str(instruction)`) renumbers its whole function every time, which is
quadratic in the function size; and every attribute, comparison and hash is a
ctypes call on a freshly made object. So the module is printed once and each
instruction takes its text from that, and every LLVM value is represented by
one `Value` that remembers what it was asked, compared by identity.

The module must not change while a view of it is in use.
"""
from __future__ import annotations

from ctypes import c_void_p, cast
from functools import cached_property

from llvmlite import binding as llvm


class Value:
    """One LLVM value (function, argument, block, instruction or constant)."""

    def __init__(self, view, ref):
        self._view, self._ref = view, ref
        self._text = None

    def full_text(self):
        """A defined function's header and instructions, as printed."""
        instructions = [str(i) for block in self.blocks for i in block.instructions]
        return "\n".join([str(self), *instructions])

    def __str__(self):
        if self._text is None:
            self._text = str(self._ref)
        return self._text

    def get_constant_value(self, signed_int=False):
        return self._ref.get_constant_value(signed_int=signed_int)

    @cached_property
    def opcode(self):
        return self._ref.opcode

    @cached_property
    def operands(self):
        return [self._view.value(ref) for ref in self._ref.operands]

    @cached_property
    def incoming_blocks(self):
        return [self._view.value(ref) for ref in self._ref.incoming_blocks]

    @cached_property
    def type(self):
        return self._view.type(self._ref.type)

    @cached_property
    def is_void(self):
        return self.type.type_kind == llvm.TypeKind.void

    @cached_property
    def name(self):
        return self._ref.name

    @cached_property
    def value_kind(self):
        return self._ref.value_kind

    @cached_property
    def is_constant(self):
        return self._ref.is_constant

    # llvmlite answers these from the iterator that made the object: true only
    # for a function or global taken from the module, not from an operand. The
    # backend asks value_kind as well, so either answer lowers the same way.
    @property
    def is_function(self):
        return self._ref.is_function

    @property
    def is_global(self):
        return self._ref.is_global

    @property
    def is_declaration(self):
        return self._ref.is_declaration

    # Functions only.
    @property
    def global_value_type(self):
        return self._ref.global_value_type

    @property
    def linkage(self):
        return self._ref.linkage

    @property
    def attributes(self):
        return self._ref.attributes

    @cached_property
    def arguments(self):
        return [self._view.value(ref) for ref in self._ref.arguments]

    @cached_property
    def blocks(self):
        blocks = [self._view.value(ref) for ref in self._ref.blocks]
        self._view.attach_text(self, blocks)
        return blocks

    # Blocks only.
    @cached_property
    def instructions(self):
        return [self._view.value(ref) for ref in self._ref.instructions]


class ModuleView:
    def __init__(self, module):
        self._values = {}
        self._types = {}
        self.definitions = {}
        self._bodies = {}
        bodies = _split_functions(str(module))
        functions = [f for f in module.functions if not f.is_declaration]
        if len(bodies) != len(functions):
            raise ValueError("cannot match the printed module with its functions")
        for ref, (header, body) in zip(functions, bodies):
            function = self.value(ref)
            # The header line, which is all the backend reads of a function's text.
            function._text = header
            self.definitions[function.name] = function
            self._bodies[function] = body

    def type(self, ref):
        """One object per LLVM type, so what is remembered on it is shared."""
        key = cast(ref._ptr, c_void_p).value
        found = self._types.get(key)
        if found is None:
            found = self._types[key] = ref
        return found

    def value(self, ref):
        key = cast(ref._ptr, c_void_p).value
        found = self._values.get(key)
        if found is None:
            found = self._values[key] = Value(self, ref)
        return found

    def attach_text(self, function, blocks):
        """Give each instruction of `function` its lines of the printed module,
        and each block its label as printed (None for an unlabelled entry)."""
        labels, texts = self._bodies[function]
        instructions = [i for block in blocks for i in block.instructions]
        if len(texts) != len(instructions):
            raise ValueError(f"cannot match the printed text of @{function.name} with its instructions")
        for instruction, text in zip(instructions, texts):
            instruction._text = text
        if len(labels) == len(blocks) - 1:
            labels = [None, *labels]
        if len(labels) != len(blocks):
            raise ValueError(f"cannot match the printed labels of @{function.name} with its blocks")
        for block, label in zip(blocks, labels):
            block.label = label


def _split_functions(text):
    """[(define line, (block labels, instruction texts))] of a printed module,
    in module order."""
    result = []
    body = None
    for line in text.split("\n"):
        if body is None:
            if line.startswith("define "):
                labels, instructions = [], []
                body = (labels, instructions)
                result.append((line, body))
        elif line == "}":
            body = None
        elif line.startswith("  "):
            if line[2:3] not in (" ", "]"):
                instructions.append(line)
            elif not line.lstrip().startswith("#"):  # not a debug record
                # A continuation: switch cases, invoke or landingpad clauses.
                instructions[-1] += "\n" + line
        elif line and not line.startswith(";"):
            label = _label(line)
            if label is not None:
                labels.append(label)
    return result


def _label(line):
    """The name in a block label line `name:` / `"quoted name":  ; preds = ...`."""
    if line.startswith('"'):
        end = line.find('":', 1)
        return None if end < 0 else line[:end + 1]
    name, separator, _ = line.partition(":")
    return name if separator else None
