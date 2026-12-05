"""WAX/WAL v4 call ABI 2: code relaxation, segment layout and relocations
(doc/spec_WAX_v4.md §8, §11).

Code holds no absolute address. R30 is the module's DATA base; TEXT addresses
are formed from the program counter (`JAL` offset 0 leaves the next address in
R31, which is free inside a function body because the prologue saved it).
Instructions whose length depends on a distance or on where a symbol lives are
`Pseudo` entries in the code until `finish` expands them.

A function pointer is the address of an 8-byte descriptor {code, DATA base} in
DATA; one descriptor per function whose address is taken or exported.
"""
from __future__ import annotations

from dataclasses import dataclass
import re

from data import CompileError, parse_type, split_top, symbol

TEXT, DATA = 1, 2  # segment kinds
RELOC_TEXT, RELOC_DATA, RELOC_IMPORT = 1, 2, 3

# Where the segments are placed while constants are evaluated, and how far each
# is moved to learn what a word refers to. Imports are IMPORT_STRIDE apart.
_TEXT_BASE, _DATA_BASE, _IMPORT_BASE = 0, 0x40000000, 0x80000000
_TEXT_PROBE, _DATA_PROBE, _IMPORT_PROBE = 0x02000000, 0x04000000, 0x08000000
_IMPORT_STRIDE = 0x00010000
_NEAR = 32000  # PC-relative distance that certainly fits a signed 16-bit offset

_NAME = r'(?:"(?:\\.|[^"\\])*"|[-a-zA-Z$._0-9]+)'
_CONSTRUCTORS = ("llvm.global_ctors", "llvm.global_dtors")
SPECIAL_GLOBALS = _CONSTRUCTORS + ("llvm.used", "llvm.compiler.used")


@dataclass
class Pseudo:
    kind: str  # "addr", "jump" or "call"
    register: int | None
    expression: object  # a fixup expression, or a code label
    size: int  # instructions, an upper bound until relaxed


LONG = {"addr": 5, "jump": 5, "call": 5}


def _align(value, alignment):
    return (value + alignment - 1) & -alignment


def references(text):
    """The @names an LLVM constant mentions (not those inside c"..." strings)."""
    text = re.sub(r'c"(?:\\.|[^"\\])*"', '""', text)
    names = []
    for match in re.finditer(r"@(" + _NAME + r")", text):
        name = match[1]
        if name.startswith('"'):
            name = re.sub(r"\\([0-9a-fA-F]{2})", lambda m: chr(int(m[1], 16)), name[1:-1])
        names.append(name)
    return names


def constructors(module):
    """llvm.global_ctors / llvm.global_dtors as INIT and FINI function names, in
    call order: constructors by ascending priority, destructors by descending."""
    result = {name: [] for name in _CONSTRUCTORS}
    for value in module.global_variables:
        if value.name not in result:
            continue
        for match in re.finditer(r"\{\s*i32\s+(\d+),\s*ptr\s+@(" + _NAME + r"),\s*ptr\s+[^}]*\}", str(value)):
            result[value.name].append((int(match[1]), match[2].strip('"')))
    init = [name for _, name in sorted(result["llvm.global_ctors"], key=lambda item: item[0])]
    fini = [name for _, name in sorted(result["llvm.global_dtors"], key=lambda item: -item[0])]
    return init, fini


class Layout2:
    """DATA and rodata layout of one module, and what each constant refers to."""

    def __init__(self, compiled):
        self.compiled = compiled
        image = compiled.image
        module = compiled.module
        init, fini = constructors(module)
        for name in init + fini:
            if name not in compiled.definitions:
                raise CompileError(f"constructor @{name} is not defined in this module")
            compiled.need_descriptor(name)
        self.init, self.fini = init, fini

        globals_ = list(image.globals)
        self.rodata, writable = [], []
        for item in globals_:
            used = references(item.initializer)
            (self.rodata if item.constant and not used else writable).append(item)
            for name in used:
                if name in compiled.definitions:
                    compiled.need_descriptor(name)
                elif name in compiled.imports:
                    compiled.need_import(name)
        zero = [item for item in writable if item.initializer.strip() in ("zeroinitializer", "0", "null", "false")]
        self.writable = [item for item in writable if item not in zero] + zero

        # DATA: import words, then function descriptors, then the globals.
        self.import_names = list(compiled.used_imports)
        if len(self.import_names) > 2048:
            raise CompileError("too many imports")
        self.got = {name: 4 * i for i, name in enumerate(self.import_names)}
        at = 4 * len(self.import_names)
        self.descriptors = {}
        for name in compiled.descriptors:
            self.descriptors[name] = at
            at += 8
        self.offsets = {}  # global name -> (segment, offset in the segment's data part)
        self.data_align = 8 if self.descriptors else 4
        for item in self.writable:
            at = _align(at, item.alignment)
            self.offsets[item.name] = (DATA, at)
            at += image.layout.size(item.typ)
            self.data_align = max(self.data_align, item.alignment)
        self.data_size = at
        at = 0
        self.text_align = 4
        for item in self.rodata:
            at = _align(at, item.alignment)
            self.offsets[item.name] = (TEXT, at)
            at += image.layout.size(item.typ)
            self.text_align = max(self.text_align, item.alignment)
        self.rodata_size = at
        if self.text_align > 4096 or self.data_align > 4096:
            raise CompileError("global alignment above 4096 is unsupported")
        self.cache = {}

    def symbols(self, text_shift=0, data_shift=0, import_shift=0):
        compiled = self.compiled
        symbols = {}
        for name, (segment, offset) in self.offsets.items():
            symbols[name] = (_TEXT_BASE + text_shift if segment == TEXT else _DATA_BASE + data_shift) + offset
        for name, offset in self.descriptors.items():
            symbols[name] = _DATA_BASE + data_shift + offset
        for i, name in enumerate(self.import_names):
            symbols[name] = _IMPORT_BASE + i * _IMPORT_STRIDE + import_shift
        for name in compiled.weak_null:
            symbols[name] = 0
        return symbols

    def evaluate(self, compute):
        """(section, value) of a constant: section 0 absolute, TEXT (offset in
        rodata), DATA (offset in DATA) or "import" with (index, addend)."""
        image = self.compiled.image
        values = []
        for shifts in ((0, 0, 0), (_TEXT_PROBE, _DATA_PROBE, _IMPORT_PROBE)):
            image.symbols.clear()
            image.symbols.update(self.symbols(*shifts))
            values.append(compute())
        return self.classify(values[0], values[1])

    def classify(self, value, moved):
        value &= 0xFFFFFFFF
        delta = (moved - value) & 0xFFFFFFFF
        if delta == 0:
            return 0, value
        if delta == _TEXT_PROBE:
            return TEXT, (value - _TEXT_BASE) & 0xFFFFFFFF
        if delta == _DATA_PROBE:
            return DATA, (value - _DATA_BASE) & 0xFFFFFFFF
        if delta == _IMPORT_PROBE:
            index = (value - _IMPORT_BASE + _IMPORT_STRIDE // 2) // _IMPORT_STRIDE
            addend = value - _IMPORT_BASE - index * _IMPORT_STRIDE
            if not 0 <= index < len(self.import_names):
                raise CompileError("a constant refers outside an imported object")
            return "import", (index, addend)
        raise CompileError("a constant combines addresses in a way that cannot be relocated")

    def target(self, expression):
        """What a code fixup refers to; cached since relaxation asks often."""
        key = repr(expression)
        if key in self.cache:
            return self.cache[key]
        image = self.compiled.image
        kind, content, *extra = expression
        if kind == "label":
            result = ("label", content)
        elif kind == "got":
            if content in self.got:
                result = ("import", (self.got[content] // 4, 0))
            else:
                result = (0, 0)
        elif kind == "constant":
            shift = extra[0] if extra else 0
            result = self.evaluate(lambda: image.resolve(content) >> shift)
        elif kind == "bytes":
            ty, text, offset = content
            _, untyped = parse_type(text, image.module)
            result = self.evaluate(lambda: int.from_bytes(
                image.constant(ty, untyped)[offset:offset + 4].ljust(4, b"\0"), "big"))
        else:
            raise CompileError(f"{kind} fixups are not available in call ABI 2")
        self.cache[key] = result
        return result


def _immediate(register, value, base=None):
    """Instructions that set register to value (plus register base)."""
    signed = value - (1 << 32) if value & 0x80000000 else value
    if -32768 <= signed <= 32767:
        return [f"ADDI R{register}, R{0 if base is None else base}, {signed}"]
    result = [f"LDIH R{register}, 0x{value >> 16 & 0xFFFF:04X}", f"LDIL R{register}, 0x{value & 0xFFFF:04X}"]
    if base is not None:
        result.append(f"ADD R{register}, R{register}, R{base}")
    return result


def expand(pseudo, position, labels, rodata_base, layout):
    """The instructions of one pseudo placed at position, given label addresses."""
    register = pseudo.register
    if pseudo.kind in ("jump", "call"):
        target = labels.get(pseudo.expression)
        if target is None:
            raise CompileError(f"unresolved function or block {pseudo.expression}")
        if -_NEAR <= target - (position + 4) <= _NEAR:
            return [f"{'JMP' if pseudo.kind == 'jump' else 'JAL'} R!{target - (position + 4)}"]
        offset = (target - (position + 4)) & 0xFFFFFFFF
        return ["JAL R!0", f"LDIH R12, 0x{offset >> 16:04X}", f"LDIL R12, 0x{offset & 0xFFFF:04X}",
                "ADD R12, R12, R31", "JR R12" if pseudo.kind == "jump" else "JALR R12"]
    section, value = layout.target(pseudo.expression)
    if section == 0:
        return _immediate(register, value)
    if section == DATA:
        return _immediate(register, value, 30)
    if section == "import":
        index, addend = value
        result = []
        if 4 * index <= 32767:
            result.append(f"LD R{register}, [R30+{4 * index}]")
        else:
            result = _immediate(register, 4 * index, 30) + [f"LD R{register}, [R{register}+0]"]
        if addend:
            if not -32768 <= addend <= 32767:
                raise CompileError("offset into an imported object is too large")
            result.append(f"ADDI R{register}, R{register}, {addend}")
        return result
    if section == "label":
        target = labels.get(value)
        if target is None:
            raise CompileError(f"unresolved function or block {value}")
    else:
        target = rodata_base + value
    offset = target - (position + 4)
    if -_NEAR <= offset <= _NEAR:
        return ["JAL R!0", f"ADDI R{register}, R31, {offset}"]
    offset &= 0xFFFFFFFF
    return ["JAL R!0", f"LDIH R{register}, 0x{offset >> 16:04X}", f"LDIL R{register}, 0x{offset & 0xFFFF:04X}",
            f"ADD R{register}, R{register}, R31"]


def relax(lines, layout):
    """Expands the pseudos with the shortest forms that reach. Returns the
    final lines, the label addresses and the code size. Code only shrinks from
    one round to the next, so distances only shrink and forms stay valid."""

    def positions():
        labels, pc = {}, 0
        for line in lines:
            if isinstance(line, Pseudo):
                pc += 4 * line.size
            elif line.startswith("    "):
                pc += 4
            elif line.endswith(":"):
                labels[line[:-1]] = pc
        return labels, pc

    changed = True
    while changed:
        changed = False
        labels, size = positions()
        rodata_base = _align(size, max(8, layout.text_align))
        pc = 0
        for line in lines:
            if isinstance(line, Pseudo):
                length = len(expand(line, pc, labels, rodata_base, layout))
                if length > line.size:
                    raise CompileError("internal error: relaxed code grew")
                pc += 4 * line.size
                if length < line.size:
                    line.size = length
                    changed = True
            elif line.startswith("    "):
                pc += 4
    labels, size = positions()
    rodata_base = _align(size, max(8, layout.text_align))
    result, pc = [], 0
    for line in lines:
        if isinstance(line, Pseudo):
            code = expand(line, pc, labels, rodata_base, layout)
            code += ["NOP"] * (line.size - len(code))
            result.extend("    " + text for text in code)
            pc += 4 * line.size
        else:
            result.append(line)
            if line.startswith("    "):
                pc += 4
    return result, labels, size


def finish(compiled, info):
    """Lays out TEXT and DATA, expands the code and builds the relocations.
    Returns the assembly of TEXT (code then rodata); info receives the rest."""
    code, image = compiled.code, compiled.image
    if compiled.entry is None:
        for name in compiled.exports:
            if name in compiled.definitions:
                compiled.need_descriptor(name)
    layout = Layout2(compiled)
    lines, labels, code_size = relax(code.lines, layout)
    rodata_base = _align(code_size, max(8, layout.text_align))

    # rodata: serialized with its own addresses, which it does not contain.
    image.symbols.clear()
    image.symbols.update(layout.symbols())
    for item in layout.rodata:
        _, offset = layout.offsets[item.name]
        lines.extend((f".ORG 0x{rodata_base + offset:08X}", f"{symbol(item.name)}:"))
        lines.extend(f".BYTE 0x{byte:02X}" for byte in image.constant(item.typ, item.initializer))
    text_end = rodata_base + layout.rodata_size if layout.rodata else code_size

    data = bytearray(layout.data_size)
    relocs = []
    for name, offset in layout.got.items():
        relocs.append((offset, RELOC_IMPORT, offset // 4))
    for name, offset in layout.descriptors.items():
        data[offset:offset + 4] = labels[symbol(name)].to_bytes(4, "big")
        relocs.append((offset, RELOC_TEXT, 0))
        relocs.append((offset + 4, RELOC_DATA, 0))
    for item in layout.writable:
        offset = layout.offsets[item.name][1]
        if item.initializer.strip() in ("zeroinitializer", "0", "null", "false"):
            continue
        image.symbols.clear()
        image.symbols.update(layout.symbols())
        raw = image.constant(item.typ, item.initializer)
        data[offset:offset + len(raw)] = raw
        if not references(item.initializer):
            continue
        image.symbols.clear()
        image.symbols.update(layout.symbols(_TEXT_PROBE, _DATA_PROBE, _IMPORT_PROBE))
        moved = image.constant(item.typ, item.initializer)
        at = 0
        while at < len(raw):
            if raw[at] == moved[at]:
                at += 1
                continue
            word = (offset + at) & ~3
            start = word - offset
            if start < 0 or start + 4 > len(raw):
                raise CompileError(f"global @{item.name}: an address is not word aligned")
            section, value = layout.classify(int.from_bytes(raw[start:start + 4], "big"),
                                             int.from_bytes(moved[start:start + 4], "big"))
            index = 0
            if section == "import":
                index, value = value
                if value < 0:
                    raise CompileError(f"global @{item.name}: a negative offset from an import")
                relocs.append((word, RELOC_IMPORT, index))
            elif section == TEXT:
                value += rodata_base
                if value > text_end:
                    raise CompileError(f"global @{item.name}: an address outside the segment")
                relocs.append((word, RELOC_TEXT, 0))
            elif section == DATA:
                if value > layout.data_size:
                    raise CompileError(f"global @{item.name}: an address outside the segment")
                relocs.append((word, RELOC_DATA, 0))
            else:
                raise CompileError(f"global @{item.name}: an address is not word aligned")
            data[word:word + 4] = (value & 0xFFFFFFFF).to_bytes(4, "big")
            at = start + 4

    locations = {}
    for name, (segment, offset) in layout.offsets.items():
        locations[name] = (segment, offset + (rodata_base if segment == TEXT else 0))
    info.update(
        data=bytes(data), data_align=layout.data_align, text_align=layout.text_align,
        text_size=_align(text_end, 4), relocs=sorted(relocs), imports=layout.import_names,
        weak=sorted(compiled.weak_imports), descriptors=dict(layout.descriptors), locations=locations,
        init=[layout.descriptors[name] for name in layout.init],
        fini=[layout.descriptors[name] for name in layout.fini],
        entry=labels.get("__llvm_src32_start", 0),
        extents={name: (labels[start], labels[end]) for name, (start, end) in compiled.extents.items()})
    return "\n".join(lines) + "\n"
