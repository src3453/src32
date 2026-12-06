"""WAX/WAL v4 image builder and reader (doc/spec_WAX_v4.md).

`build` lays out a file from segments, symbol tables and relocations. Like
wax3.py it writes what it is given: rule checks belong to the loader, so
tests can build invalid images and patch fields through `Image.layout`.
`read` returns the parts of a file; it checks only what reading needs.
"""
from dataclasses import dataclass, field
import lzma
import struct

MAGIC = b"WAX\x00"
VERSION = 4
TYPE_WAX, TYPE_WAL = 1, 2
ARCH_SRC32 = 1
CALL_ABI = 2
HEADER_SIZE = 32
SECTION_SIZE = 24
REQUIRED = 1

INFO, STRINGS, SEGMENTS, DEPENDS, EXPORTS, IMPORTS, RELOCS, INIT, FINI, METADATA, DEBUG = range(1, 12)
SECTION_ENTRY = {INFO: 48, STRINGS: 1, SEGMENTS: 32, DEPENDS: 16, EXPORTS: 24, IMPORTS: 24,
                 RELOCS: 8, INIT: 4, FINI: 4, METADATA: 1, DEBUG: 1}
OPTIONAL_SECTIONS = (METADATA, DEBUG)

TEXT, DATA = 1, 2  # segment kinds
CODEC_NONE, CODEC_RLE, CODEC_LZMA = 0, 1, 2
CODECS = {"none": CODEC_NONE, "rle": CODEC_RLE, "lzma": CODEC_LZMA}
LZMA_DICTIONARY = 0x10000
FUNCTION, OBJECT = 1, 2
WEAK = 1
RELOC_TEXT, RELOC_DATA, RELOC_IMPORT = 1, 2, 3


@dataclass
class Segment:
    data: bytes = b""
    memory_size: int | None = None  # default: len(data)
    alignment: int = 4
    codec: int = CODEC_NONE  # requested; falls back to none unless it is smaller
    stored: bytes | None = None  # tests: the payload to write as is, under `codec`


@dataclass
class Dependency:
    library_id: str
    abi_major: int = 1
    min_minor: int = 0


@dataclass
class Export:
    name: str
    kind: int
    segment: int
    value: int  # offset in the segment; for a function, of its descriptor in DATA
    size: int
    signature: str | None = None


@dataclass
class Import:
    dependency: int
    name: str
    kind: int
    size: int = 0
    signature: str | None = None
    flags: int = 0


@dataclass
class Reloc:
    offset: int  # in DATA
    kind: int
    index: int = 0  # import number for RELOC_IMPORT


@dataclass
class Image:
    data: bytearray
    layout: dict  # file offsets: 'sections' (table), section type -> offset, 'payloads' [offset, ...]

    def put32(self, offset, value):
        struct.pack_into(">I", self.data, offset, value & 0xFFFFFFFF)

    def get32(self, offset):
        return struct.unpack_from(">I", self.data, offset)[0]


def _align4(n):
    return (n + 3) & ~3


def rle_compress(data):
    """PackBits, as cpt_rle_compress writes it: control 0..127 copies n+1
    bytes, 129..255 repeats the next byte 257-c times; 128 is invalid."""
    out = bytearray()
    i, n = 0, len(data)
    while i < n:
        run = 1
        while i + run < n and run < 128 and data[i + run] == data[i]:
            run += 1
        if run >= 3 or (run == 2 and i and data[i - 1] == data[i]):
            out += bytes((257 - run, data[i]))
            i += run
            continue
        end = i + 1
        while end < n and end - i < 128 and not (end + 2 < n and data[end] == data[end + 1] == data[end + 2]):
            end += 1
        out.append(end - i - 1)
        out += data[i:end]
        i = end
    return bytes(out)


def rle_decompress(data):
    out = bytearray()
    i = 0
    while i < len(data):
        control = data[i]
        i += 1
        if control < 128:
            if len(data) - i < control + 1:
                raise ValueError("truncated RLE data")
            out += data[i:i + control + 1]
            i += control + 1
        elif control == 128 or i >= len(data):
            raise ValueError("invalid RLE data")
        else:
            out += data[i:i + 1] * (257 - control)
            i += 1
    return bytes(out)


def lzma_compress(data, dictionary=LZMA_DICTIONARY):
    """An LZMA-Alone stream with the size in the header and an end marker, as
    cpt_lzma_compress writes it (foundation/lib/lzma)."""
    filters = [{"id": lzma.FILTER_LZMA1, "preset": 9, "dict_size": dictionary, "lc": 3, "lp": 0, "pb": 2}]
    packed = bytearray(lzma.compress(data, format=lzma.FORMAT_ALONE, filters=filters))
    packed[5:13] = struct.pack("<Q", len(data))  # Python writes "unknown size"
    return bytes(packed)


def compress(codec, data):
    if codec == CODEC_RLE:
        return rle_compress(data)
    if codec == CODEC_LZMA:
        return lzma_compress(data)
    return bytes(data)


def decompress(codec, stored):
    if codec == CODEC_NONE:
        return bytes(stored)
    if codec == CODEC_RLE:
        return rle_decompress(stored)
    if codec == CODEC_LZMA:
        return lzma.decompress(stored, format=lzma.FORMAT_ALONE)
    raise ValueError(f"unknown codec {codec}")


class _Strings:
    def __init__(self):
        self.table = bytearray(b"\0")
        self.offsets = {}

    def add(self, text):
        if text is None:
            return 0
        if text not in self.offsets:
            self.offsets[text] = len(self.table)
            self.table += text.encode("ascii") + b"\0"
        return self.offsets[text]


def metadata_records(metadata):
    out = bytearray()
    for key, value in metadata.items():
        key = key.encode("ascii")
        value = value.encode("utf-8") if isinstance(value, str) else bytes(value)
        out += struct.pack(">II", len(key), len(value))
        for part in (key, value):
            out += part + bytes(_align4(len(part)) - len(part))
    return bytes(out)


def build(kind="wax", *, image_id, text, data=None, abi_major=1, abi_minor=0, os_id="foundation",
          os_major=1, os_min_minor=0, entry=0, stack_size=0, heap_hint=0, deps=(), exports=(),
          imports=(), relocs=(), init=(), fini=(), metadata=None, debug=b"", extra_sections=(),
          call_abi=CALL_ABI):
    """Returns an Image. Tables are written in the order given; empty ones are
    left out. extra_sections adds (type, flags, entry_size, bytes) entries."""
    file_type = {"wax": TYPE_WAX, "wal": TYPE_WAL}[kind]
    strings = _Strings()
    info_words = [strings.add(image_id), abi_major, abi_minor, strings.add(os_id), os_major, os_min_minor,
                  entry, stack_size, heap_hint, 0, 0, 0]
    dep_rows = [(strings.add(d.library_id), d.abi_major, d.min_minor, 0) for d in deps]
    export_rows = [(strings.add(e.name), e.kind, e.segment, e.value, e.size, strings.add(e.signature))
                   for e in exports]
    import_rows = [(i.dependency, strings.add(i.name), i.kind, i.size, strings.add(i.signature), i.flags)
                   for i in imports]

    def rows(table, width):
        return b"".join(struct.pack(">%dI" % width, *(v & 0xFFFFFFFF for v in row)) for row in table)

    segments, payloads = [], []
    for kind_number, segment in ((TEXT, text), (DATA, data)):
        if segment is None:
            continue
        raw = bytes(segment.data)
        memory_size = len(raw) if segment.memory_size is None else segment.memory_size
        codec = segment.codec
        if segment.stored is not None:
            stored = bytes(segment.stored)
        else:
            stored = compress(codec, raw) if raw else b""
            if codec and len(stored) >= len(raw):
                codec, stored = CODEC_NONE, raw  # compression must save space (spec §5.1)
        segments.append([kind_number, segment.alignment, 0, len(stored), len(raw), memory_size, codec, 0])
        payloads.append(stored)

    sections = [(INFO, REQUIRED, 48, rows([info_words], 12)),
                (STRINGS, REQUIRED, 1, bytes(strings.table)),
                (SEGMENTS, REQUIRED, 32, None)]
    for section, entry_size, content in (
            (DEPENDS, 16, rows(dep_rows, 4)), (EXPORTS, 24, rows(export_rows, 6)),
            (IMPORTS, 24, rows(import_rows, 6)),
            (RELOCS, 8, rows([(r.offset, r.kind | r.index << 8) for r in relocs], 2)),
            (INIT, 4, rows([(v,) for v in init], 1)), (FINI, 4, rows([(v,) for v in fini], 1)),
            (METADATA, 1, metadata_records(metadata or {})), (DEBUG, 1, bytes(debug))):
        if content:
            flags = 0 if section in OPTIONAL_SECTIONS else REQUIRED
            sections.append((section, flags, entry_size, content))
    sections += list(extra_sections)
    sections.sort(key=lambda s: s[0])

    layout = {"sections": HEADER_SIZE, "payloads": []}
    at = HEADER_SIZE + SECTION_SIZE * len(sections)
    placed = []
    for section, flags, entry_size, content in sections:
        size = 32 * len(segments) if section == SEGMENTS else len(content)
        layout[section] = at
        placed.append((section, flags, at, size, entry_size, size // entry_size if entry_size else 0))
        at = _align4(at + size)
    for row, stored in zip(segments, payloads):
        row[2] = at if stored else 0
        layout["payloads"].append(row[2])
        at = _align4(at + len(stored))

    out = bytearray(at)
    struct.pack_into(">4sHHHHIIIII", out, 0, MAGIC, VERSION, file_type, ARCH_SRC32, 0, HEADER_SIZE,
                     at, call_abi, len(sections), HEADER_SIZE)
    for i, row in enumerate(placed):
        struct.pack_into(">6I", out, HEADER_SIZE + SECTION_SIZE * i, *row)
    for section, _flags, _entry_size, content in sections:
        if section == SEGMENTS:
            content = rows(segments, 8)
        out[layout[section]:layout[section] + len(content)] = content
    for row, stored in zip(segments, payloads):
        out[row[2]:row[2] + len(stored)] = stored
    return Image(out, layout)


@dataclass
class Library:
    """What a linker needs from a WAL: its identity and exports."""
    image_id: str
    abi_major: int
    abi_minor: int
    call_abi: int
    os_id: str
    os_major: int
    exports: list


@dataclass
class File:
    type: int
    call_abi: int
    image_id: str
    abi_major: int
    abi_minor: int
    os_id: str
    os_major: int
    os_min_minor: int
    entry: int
    stack_size: int
    heap_hint: int
    sections: dict  # type -> (flags, offset, size, entry_size, count)
    segments: list = field(default_factory=list)  # (kind, Segment with the stored and raw bytes)
    deps: list = field(default_factory=list)
    exports: list = field(default_factory=list)
    imports: list = field(default_factory=list)
    relocs: list = field(default_factory=list)
    init: list = field(default_factory=list)
    fini: list = field(default_factory=list)
    metadata: dict = field(default_factory=dict)

    def segment(self, kind):
        return next((s for k, s in self.segments if k == kind), None)


def read(data):
    data = bytes(data)
    try:
        return _read(data)
    except (struct.error, KeyError, UnicodeDecodeError, lzma.LZMAError) as exc:
        raise ValueError(f"malformed WAX v4 file: {exc}") from exc


def _read(data):
    if len(data) < HEADER_SIZE or data[:4] != MAGIC:
        raise ValueError("not a WAX/WAL file")
    _, version, file_type, _arch, _flags, _header, size, call_abi, count, table = \
        struct.unpack_from(">4sHHHHIIIII", data, 0)
    if version != VERSION:
        raise ValueError("not a WAX v4 file")
    if size != len(data) or count > 64:
        raise ValueError("malformed WAX v4 header")
    sections = {}
    for i in range(count):
        kind, flags, offset, length, entry_size, items = struct.unpack_from(">6I", data, table + 24 * i)
        if offset + length > len(data):
            raise ValueError("section outside the file")
        sections[kind] = (flags, offset, length, entry_size, items)

    def content(kind):
        if kind not in sections:
            return b""
        _, offset, length, _, _ = sections[kind]
        return data[offset:offset + length]

    strings = content(STRINGS)

    def text(offset):
        if offset == 0:
            return None
        end = strings.find(b"\0", offset)
        if offset >= len(strings) or end < 0:
            raise ValueError("bad string offset")
        return strings[offset:end].decode("ascii")

    def rows(kind, width):
        return list(struct.iter_unpack(">%dI" % width, content(kind)))

    info = struct.unpack(">12I", content(INFO))
    result = File(file_type, call_abi, text(info[0]), info[1], info[2], text(info[3]), info[4], info[5],
                  info[6], info[7], info[8], sections)
    for kind, alignment, offset, stored, raw, memory_size, codec, _ in rows(SEGMENTS, 8):
        payload = data[offset:offset + stored]
        result.segments.append((kind, Segment(decompress(codec, payload), memory_size, alignment, codec,
                                              payload)))
    result.deps = [Dependency(text(r[0]), r[1], r[2]) for r in rows(DEPENDS, 4)]
    result.exports = [Export(text(r[0]), r[1], r[2], r[3], r[4], text(r[5])) for r in rows(EXPORTS, 6)]
    result.imports = [Import(r[0], text(r[1]), r[2], r[3], text(r[4]), r[5]) for r in rows(IMPORTS, 6)]
    result.relocs = [Reloc(r[0], r[1] & 0xFF, r[1] >> 8) for r in rows(RELOCS, 2)]
    result.init = [r[0] for r in rows(INIT, 1)]
    result.fini = [r[0] for r in rows(FINI, 1)]
    records, at = content(METADATA), 0
    while at + 8 <= len(records):
        key_length, value_length = struct.unpack_from(">II", records, at)
        at += 8
        key = records[at:at + key_length].decode("ascii")
        at += _align4(key_length)
        result.metadata[key] = records[at:at + value_length]
        at += _align4(value_length)
    return result


def read_library(data):
    """Reads a WAL's identity and export table, like wax3.read_library."""
    image = read(data)
    if image.type != TYPE_WAL:
        raise ValueError("not a WAX v4 library (WAL)")
    return Library(image.image_id, image.abi_major, image.abi_minor, image.call_abi, image.os_id,
                   image.os_major, image.exports)
