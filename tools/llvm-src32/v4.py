"""WAX/WAL v4 output for the LLVM driver (doc/spec_WAX_v4.md).

The backend emits call ABI 2 code (abi2.py); this module reads export lists
(the format of v3.py with the wider signature types of spec §11.4), binds
imports, including weak ones (`extern_weak` declarations), and builds the file
with tools/wax/wax4.py.
"""
from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
import re

from data import CompileError
from v3 import ExportSpec, FUNCTION, OBJECT, Imports

# C-visible names of the signature types; signedness is not part of LLVM IR.
_LLVM = {"i8": "i8", "u8": "i8", "i16": "i16", "u16": "i16", "i32": "i32", "u32": "i32",
         "i64": "i64", "u64": "i64", "f32": "float", "f64": "double", "ptr": "ptr", "fnptr": "ptr",
         "void": "void"}
_TYPE = "(?:i8|u8|i16|u16|i32|u32|i64|u64|f32|f64|ptr|fnptr)"
_SIGNATURE = re.compile(rf"fn\(((?:{_TYPE})(?:,{_TYPE})*(?:,\.\.\.)?)?\)->({_TYPE}|void)\Z")
_SYMBOL = re.compile(r"[A-Za-z_][A-Za-z0-9_]*\Z")
RUNTIME_START = "fnd_runtime_start"


def read_exports(path: Path) -> list[ExportSpec]:
    result, seen = [], set()
    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        words = line.split("#", 1)[0].split()
        if not words:
            continue
        where = f"{path}:{number}"
        if len(words) != 2:
            raise CompileError(f"{where}: expected '<name> <signature>' or '<name> object'")
        name, what = words
        if len(name) > 127 or not _SYMBOL.match(name):
            raise CompileError(f"{where}: invalid symbol name {name!r}")
        if name in seen:
            raise CompileError(f"{where}: {name} is exported twice")
        seen.add(name)
        if what == "object":
            result.append(ExportSpec(name, OBJECT, None))
        else:
            if not _SIGNATURE.match(what):
                raise CompileError(f"{where}: invalid signature {what!r} (WAX v4 §11.4)")
            result.append(ExportSpec(name, FUNCTION, what))
    if not result:
        raise CompileError(f"{path}: a library must export at least one symbol")
    return result


def check_prototype(function, signature, what):
    """The LLVM function type must be the machine type the signature names."""
    match = _SIGNATURE.match(signature)
    if not match:
        raise CompileError(f"{what}: invalid signature {signature!r}")
    arguments = match[1].split(",") if match[1] else []
    variadic = bool(arguments) and arguments[-1] == "..."
    if variadic:
        arguments.pop()
    header = str(function).strip().splitlines()[0] if function.is_declaration else \
        next(line for line in str(function).splitlines() if line.startswith("define "))
    if re.search(r"\b(?:sret|byval)\b", header):
        raise CompileError(f"{what}: aggregates must be passed through explicit pointers (WAX v4 §11.4)")
    types = [str(a.type) for a in function.arguments]
    result = str(function.global_value_type.get_function_return())
    if (function.global_value_type.is_function_vararg != variadic
            or types != [_LLVM[t] for t in arguments] or result != _LLVM[match[2]]):
        found = f"({', '.join(types)}{', ...' if function.global_value_type.is_function_vararg else ''}) -> {result}"
        raise CompileError(f"{what}: the C prototype {found} does not match {signature}")


@dataclass
class Binding:
    library: int
    name: str
    kind: int
    size: int
    signature: str | None
    weak: bool


def resolve_imports(module, layout, libraries, wax4, runtime_hook=False) -> Imports:
    """Binds each undefined symbol that a library exports. A WAX also binds the
    runtime hook if a library offers it and the program does not define it."""
    providers = {}
    for index, library in enumerate(libraries):
        for export in library.exports:
            if export.name in providers:
                other = libraries[providers[export.name][0]].image_id
                raise CompileError(f"{export.name} is exported by both {other} and {library.image_id}")
            providers[export.name] = (index, export)
    kinds, entries = {}, []
    undefined = [(f, True) for f in module.functions
                 if f.is_declaration and not f.name.startswith(("llvm.", "cpt32_"))]
    undefined += [(g, False) for g in module.global_variables if g.is_declaration]
    for value, is_function in sorted(undefined, key=lambda item: item[0].name):
        if value.name not in providers:
            continue
        index, export = providers[value.name]
        what = f"import {value.name} from {libraries[index].image_id}"
        weak = value.linkage.name == "external_weak"
        if is_function:
            if export.kind != wax4.FUNCTION:
                raise CompileError(f"{what}: the library exports an object, not a function")
            check_prototype(value, export.signature, what)
            entries.append(Binding(index, value.name, FUNCTION, 0, export.signature, weak))
            kinds[value.name] = "function"
        else:
            if export.kind != wax4.OBJECT:
                raise CompileError(f"{what}: the library exports a function, not an object")
            size = layout.size(value.global_value_type)
            if size != export.size:
                raise CompileError(f"{what}: object size {size} differs from the exported {export.size}")
            entries.append(Binding(index, value.name, OBJECT, size, None, weak))
            kinds[value.name] = "object"
    defined = {f.name for f in module.functions if not f.is_declaration}
    if runtime_hook and RUNTIME_START in providers and RUNTIME_START not in kinds and RUNTIME_START not in defined:
        index, export = providers[RUNTIME_START]
        entries.append(Binding(index, RUNTIME_START, FUNCTION, 0, export.signature, False))
        kinds[RUNTIME_START] = "function"
    return Imports(kinds, entries, libraries)


def exports_table(specs, module, layout, info, wax4):
    definitions = {f.name: f for f in module.functions if not f.is_declaration}
    globals_ = {g.name: g for g in module.global_variables if not g.is_declaration}
    table = []
    for spec in specs:
        if spec.kind == FUNCTION:
            if spec.name not in definitions:
                raise CompileError(f"exported function {spec.name} is not defined")
            check_prototype(definitions[spec.name], spec.signature, f"export {spec.name}")
            table.append(wax4.Export(spec.name, wax4.FUNCTION, wax4.DATA, info["descriptors"][spec.name], 8,
                                     spec.signature))
        else:
            if spec.name not in globals_:
                raise CompileError(f"exported object {spec.name} is not a defined global")
            size = layout.size(globals_[spec.name].global_value_type)
            if not size:
                raise CompileError(f"exported object {spec.name} has size 0")
            segment, offset = info["locations"][spec.name]
            table.append(wax4.Export(spec.name, wax4.OBJECT, segment, offset, size, None))
    return sorted(table, key=lambda e: e.name.encode("ascii"))


def pack(wax4, *, kind, image_id, info, imports, text, compress=0, **options):
    """Builds the file. Only imports the code refers to are listed, and only
    the libraries those come from."""
    bindings = {entry.name: entry for entry in imports.entries}
    # Written in (dependency, name) order, which the loader checks in one pass;
    # the code's import numbers (its GOT order) are renumbered to match.
    names = sorted(info["imports"], key=lambda name: (bindings[name].library, name))
    used = [bindings[name] for name in names]
    position = {name: index for index, name in enumerate(names)}
    relocs = [(offset, kind, position[info["imports"][index]] if kind == wax4.RELOC_IMPORT else index)
              for offset, kind, index in info["relocs"]]
    libraries = sorted({entry.library for entry in used})
    dependency = {library: position for position, library in enumerate(libraries)}
    deps = [wax4.Dependency(imports.libraries[i].image_id, imports.libraries[i].abi_major,
                            imports.libraries[i].abi_minor) for i in libraries]
    table = [wax4.Import(dependency[e.library], e.name, e.kind, e.size, e.signature,
                         wax4.WEAK if e.weak else 0) for e in used]
    # DATA: the file keeps it only up to its last nonzero or relocated word.
    data, memory_size = info["data"], len(info["data"])
    keep = (len(data.rstrip(b"\0")) + 3) & ~3
    if relocs:
        keep = max(keep, relocs[-1][0] + 4)
    segment = None
    if memory_size:
        segment = wax4.Segment(data[:keep], memory_size, info["data_align"], compress)
    return wax4.build(
        kind, image_id=image_id, text=wax4.Segment(text, len(text), info["text_align"], compress), data=segment,
        deps=deps, imports=table, relocs=[wax4.Reloc(*entry) for entry in relocs],
        init=info["init"], fini=info["fini"], **options).data
