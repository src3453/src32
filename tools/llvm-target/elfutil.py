"""A reader for the big-endian ELF32 objects that the SRC32 LLVM target writes.

Only what the tests need: sections by name, symbols and RELA relocations.
"""

import shutil
import struct
import subprocess
from dataclasses import dataclass


@dataclass
class Section:
    name: str
    type: int
    flags: int
    addr: int
    offset: int
    size: int
    link: int
    info: int
    addralign: int
    entsize: int
    data: bytes


@dataclass
class Rela:
    offset: int
    sym: int
    type: int
    addend: int


class Elf32BE:
    def __init__(self, blob: bytes):
        if blob[:4] != b"\x7fELF" or blob[4] != 1 or blob[5] != 2:
            raise ValueError("not a big-endian ELF32 file")
        self.blob = blob
        (self.type, self.machine, _version, self.entry, _phoff, shoff, self.flags,
         _ehsize, _phentsize, _phnum, shentsize, shnum, shstrndx) = struct.unpack(
            ">HHIIIIIHHHHHH", blob[16:52])
        raw = []
        for i in range(shnum):
            raw.append(struct.unpack(">IIIIIIIIII", blob[shoff + i * shentsize:shoff + (i + 1) * shentsize]))
        strtab = blob[raw[shstrndx][4]:raw[shstrndx][4] + raw[shstrndx][5]]
        self.sections = []
        for name, typ, flags, addr, off, size, link, info, align, entsize in raw:
            end = strtab.index(b"\0", name)
            data = b"" if typ == 8 else blob[off:off + size]
            self.sections.append(Section(strtab[name:end].decode(), typ, flags, addr, off, size, link, info, align, entsize, data))

    def section(self, name: str) -> Section:
        for s in self.sections:
            if s.name == name:
                return s
        raise KeyError(name)

    def symbols(self):
        symtab = self.section(".symtab")
        strtab = self.sections[symtab.link].data
        out = []
        for i in range(0, symtab.size, 16):
            name, value, size, info, other, shndx = struct.unpack(">IIIBBH", symtab.data[i:i + 16])
            end = strtab.index(b"\0", name)
            out.append((strtab[name:end].decode(), value, size, info, shndx))
        return out

    def relocations(self, section_name: str):
        rela = self.section(".rela" + section_name)
        out = []
        for i in range(0, rela.size, 12):
            offset, info, addend = struct.unpack(">IIi", rela.data[i:i + 12])
            out.append(Rela(offset, info >> 8, info & 0xFF, addend))
        return out


def which_src32(tool):
    """A tool found on PATH, only if it is a build with the SRC32 target (stock LLVM has none)."""
    path = shutil.which(tool)
    if not path:
        return None
    query = "--print-targets" if tool == "clang" else "--version"
    result = subprocess.run([path, query], stdin=subprocess.DEVNULL, capture_output=True, text=True)
    return path if "src32" in result.stdout else None
