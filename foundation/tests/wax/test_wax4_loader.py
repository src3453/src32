"""Host tests of the loader core with WAX/WAL v4 (doc/spec_WAX_v4.md §14):
placement, relocation, startup information, codecs and rejections. Execution
and protection faults run on src32_testbench in foundation/tests/wax4.

Run: python -m unittest discover -s foundation/tests/wax -v
CC selects the host C compiler (default: cc, gcc or clang on PATH).
"""
import ctypes
import lzma
import struct
import sys
import unittest

import test_wax_loader as v3_tests  # the module, so its tests do not run twice
from test_wax_loader import (ABI_MISMATCH, DEPENDENCY_CYCLE, DEPENDENCY_MISSING, FORMAT, OK, RESOURCE_LIMIT,
                             ROOT, SYMBOL_MISMATCH, SYMBOL_MISSING, UNSUPPORTED, WINDOW)

sys.path.insert(0, str(ROOT / "tools/wax"))
import wax3  # noqa: E402
import wax4  # noqa: E402
from wax4 import (DATA, FUNCTION, OBJECT, RELOC_DATA, RELOC_IMPORT, RELOC_TEXT, TEXT, WEAK,  # noqa: E402
                  Dependency, Export, Import, Reloc, Segment)

RX, RW = 5, 3
SIG = "fn(u32)->u32"
BASE = 0x110000  # where TEXT goes in these tests (host_set_load_base)
TEXT_BYTES = bytes(range(1, 65))


def words(*values):
    return struct.pack(">%dI" % len(values), *values)


def lib(name="a", *, data=None, text=None, exports=None, relocs=None, **kw):
    """A WAL with a function descriptor at DATA 0 (code TEXT+8) and an object
    holding a pointer to itself at DATA 8."""
    data = data or Segment(words(8, 0, 8), 32)
    relocs = [Reloc(0, RELOC_TEXT), Reloc(4, RELOC_DATA), Reloc(8, RELOC_DATA)] if relocs is None else relocs
    exports = [Export("f", FUNCTION, DATA, 0, 8, SIG), Export("v", OBJECT, DATA, 8, 4)] \
        if exports is None else exports
    return wax4.build("wal", image_id=name, text=text or Segment(TEXT_BYTES), data=data, exports=exports,
                      relocs=relocs, **kw)


def app(*, text=None, data=None, deps=(Dependency("a"),), imports=None, relocs=None, **kw):
    """Imports f and v of "a" into DATA 0 and 4."""
    imports = [Import(0, "f", FUNCTION, 0, SIG), Import(0, "v", OBJECT, 4)] if imports is None else imports
    if data is None:
        data = Segment(words(0, 2), 16)
    if relocs is None:
        relocs = [Reloc(0, RELOC_IMPORT, 0), Reloc(4, RELOC_IMPORT, 1)] if imports else []
    kw.setdefault("stack_size", 0x1000)
    return wax4.build("wax", image_id="app", text=text or Segment(TEXT_BYTES), data=data, deps=deps,
                      imports=imports, relocs=relocs, **kw)


class Loader4Tests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        v3_tests.LoaderTests.setUpClass.__func__(cls)

    @classmethod
    def tearDownClass(cls):
        v3_tests.LoaderTests.tearDownClass.__func__(cls)

    def setUp(self):
        self.lib.host_set_load_base(BASE)
        self.lib.host_set_no_work(0)

    def tearDown(self):
        self.lib.host_set_load_base(0)

    plan = v3_tests.LoaderTests.plan

    def load(self, exe, libs=()):
        result = self.plan(exe, libs)
        self.assertEqual((result.error, self.lib.host_load_error()), (OK, OK))
        out = (ctypes.c_uint32 * 18)()
        self.lib.host_v4(out)
        result.ugp, result.startup = out[0], out[1]
        result.text = [out[2 + 2 * i] for i in range(result.count)]
        result.data = [out[3 + 2 * i] for i in range(result.count)]
        return result

    def bytes_at(self, result, address, length):
        return result.ram[address - WINDOW[0]:address - WINDOW[0] + length]

    def rejects(self, error, exe, libs=()):
        """Refused by the plan, or (for what only the segment bytes show) by loading."""
        result = self.plan(exe, libs)
        got = result.error or self.lib.host_load_error()
        self.assertEqual(got, error)

    def test_placement_relocation_and_startup(self):
        for base in (BASE, BASE + 0x20000):
            self.lib.host_set_load_base(base)
            r = self.load(app(), [lib()])
            a_text, a_data = r.text[1], r.data[1]
            self.assertEqual((a_text, r.text[0]), (base, base + 64))  # the library first
            self.assertEqual((a_data, r.data[0]), (base + 0x1000, base + 0x1000 + 32))
            self.assertEqual(r.regions, [(base - 0x1000, base, RW), (base, base + 128, RX),
                                         (a_data, r.top, RW)])
            self.assertEqual((r.entry, r.ugp, r.stack_top), (r.text[0], r.data[0], base))
            self.assertEqual(self.bytes_at(r, a_data, 32), words(a_text + 8, a_data, a_data + 8) + bytes(20))
            # the function import is the provider's descriptor; the object import has its addend
            self.assertEqual(self.bytes_at(r, r.data[0], 16), words(a_data, a_data + 8 + 2) + bytes(8))
            self.assertEqual(self.bytes_at(r, base - 0x1000, 0x1000), bytes(0x1000))
            self.assertEqual(r.startup, r.data[0] + 16)
            self.assertEqual(self.bytes_at(r, r.startup, 20), words(20, 0, r.startup + 20, 0, r.startup + 20))

    def test_data_libraries_need_three_regions(self):
        names = ["a", "b", "c", "d", "e", "g"]
        deps = tuple(Dependency(n) for n in names)
        imports = [Import(i, "f", FUNCTION, 0, SIG) for i in range(len(names))]
        exe = app(deps=deps, imports=imports, data=Segment(words(*[0] * 6)),
                  relocs=[Reloc(4 * i, RELOC_IMPORT, i) for i in range(6)])
        r = self.load(exe, [lib(n) for n in names])
        self.assertEqual((r.count, len(r.regions)), (7, 3))

    def test_init_and_fini_order(self):
        provider = lib(init=[0], fini=[0])
        exe = app(init=[8], fini=[8], data=Segment(words(0, 2, 4, 0)),
                  relocs=[Reloc(0, RELOC_IMPORT, 0), Reloc(4, RELOC_IMPORT, 1), Reloc(8, RELOC_TEXT),
                          Reloc(12, RELOC_DATA)])
        r = self.load(exe, [provider])
        mine, theirs = r.data[0] + 8, r.data[1]
        info = self.bytes_at(r, r.startup, 36)
        self.assertEqual(info, words(20, 2, r.startup + 20, 2, r.startup + 28,
                                     theirs, mine,   # initialization: the library first
                                     mine, theirs))  # finalization: the program first

    def test_codecs(self):
        text = b"abcd" * 100 + bytes(200)
        data = bytes([7]) * 5000 + bytes(range(256)) * 3
        for codec in (wax4.CODEC_RLE, wax4.CODEC_LZMA):
            for source in (data, bytes(range(1, 5)), bytes(70000)):
                exe = app(text=Segment(text, codec=codec), imports=[], deps=(),
                          data=Segment(source, len(source) + 40, codec=codec))
                r = self.load(exe)
                self.assertEqual(self.bytes_at(r, r.text[0], len(text)), text)
                self.assertEqual(self.bytes_at(r, r.data[0], len(source) + 40), source + bytes(40))
                used = wax4.read(bytes(exe.data)).segment(DATA).codec
                self.assertEqual(used, codec if len(source) > 4 else 0)

    def stored(self, codec, stored, raw=1000):
        """An image whose DATA claims raw bytes and holds stored under codec."""
        return app(imports=[], deps=(),
                   data=Segment(bytes(raw), raw, codec=codec, stored=stored))

    def test_codec_rejections(self):
        plain = bytes([5]) * 1000
        rle, packed = wax4.rle_compress(plain), wax4.lzma_compress(plain)
        self.load(self.stored(1, rle))
        self.load(self.stored(2, packed))
        self.rejects(FORMAT, self.stored(1, rle[:-1]))             # truncated
        self.rejects(FORMAT, self.stored(1, rle + b"\x00\x01"))    # trailing input
        self.rejects(FORMAT, self.stored(1, rle, raw=999))         # longer output
        self.rejects(FORMAT, self.stored(1, rle, raw=1001))        # shorter output
        self.rejects(FORMAT, self.stored(1, b"\x80\x05"))          # invalid control
        self.rejects(FORMAT, self.stored(2, packed[:-8]))
        self.rejects(FORMAT, self.stored(2, packed + b"junk"))
        self.rejects(FORMAT, self.stored(2, packed[:12]))
        for raw in (999, 1001):  # the header's size must be raw_size
            self.rejects(FORMAT, self.stored(2, packed, raw=raw))
        patched = bytearray(packed)
        patched[5:9] = (999).to_bytes(4, "little")  # the stream holds one byte more
        self.rejects(FORMAT, self.stored(2, bytes(patched), raw=999))
        big = bytearray(packed)
        big[1:5] = (0x20000).to_bytes(4, "little")
        self.rejects(FORMAT, self.stored(2, bytes(big)))
        wide = bytearray(packed)
        wide[0] = (2 * 5 + 4) * 9 + 3  # pb 2, lp 4, lc 3
        self.rejects(FORMAT, self.stored(2, bytes(wide)))
        self.rejects(UNSUPPORTED, self.stored(3, b"x"))
        self.rejects(FORMAT, self.stored(1, bytes(1000)))          # compression must save space
        self.lib.host_set_no_work(1)
        self.rejects(UNSUPPORTED, self.stored(2, packed))
        self.load(self.stored(1, rle))

    def test_weak_and_symbol_checks(self):
        weak = [Import(0, "f", FUNCTION, 0, SIG), Import(0, "gone", FUNCTION, 0, SIG, WEAK)]
        exe = app(imports=weak, data=Segment(words(0, 0)))
        r = self.load(exe, [lib()])
        self.assertEqual(self.bytes_at(r, r.data[0], 8), words(r.data[1], 0))
        self.rejects(SYMBOL_MISSING, app(imports=[Import(0, "gone", FUNCTION, 0, SIG)],
                                         relocs=[Reloc(0, RELOC_IMPORT, 0)]), [lib()])
        self.rejects(SYMBOL_MISMATCH, app(imports=[Import(0, "f", FUNCTION, 0, "fn()->void", WEAK)],
                                          relocs=[Reloc(0, RELOC_IMPORT, 0)]), [lib()])
        self.rejects(SYMBOL_MISMATCH, app(imports=[Import(0, "v", OBJECT, 8)],
                                          relocs=[Reloc(0, RELOC_IMPORT, 0)]), [lib()])

    def test_dependencies(self):
        self.rejects(DEPENDENCY_MISSING, app())
        self.rejects(DEPENDENCY_MISSING, app(deps=(Dependency("a", 1, 3),)), [lib()])
        old = wax3.build("wal", image_id="a", blocks=[wax3.Block(0, bytes(16), perm=wax3.PERM_RX)],
                         exports=[wax3.Export("f", wax3.FUNCTION, 0, 4, SIG)])
        self.rejects(ABI_MISMATCH, app(), [old])  # no other call ABI
        self.load(app(), [old, lib()])
        cycle = lib(deps=(Dependency("app"),), imports=[Import(0, "f", FUNCTION, 0, SIG, WEAK)],
                    relocs=[Reloc(0, RELOC_TEXT), Reloc(4, RELOC_DATA), Reloc(12, RELOC_IMPORT, 0)])
        other = lib("app", deps=(Dependency("a"),), imports=[Import(0, "f", FUNCTION, 0, SIG)],
                    relocs=[Reloc(0, RELOC_TEXT), Reloc(4, RELOC_DATA), Reloc(12, RELOC_IMPORT, 0)])
        self.rejects(DEPENDENCY_CYCLE, app(imports=[Import(0, "f", FUNCTION, 0, SIG)],
                                           relocs=[Reloc(0, RELOC_IMPORT, 0)]), [cycle, other])

    def test_sections(self):
        vendor = (0x80000001, 0, 1, b"anything")
        self.load(app(extra_sections=[vendor], metadata={"app.name": "t"}, debug=b"d"), [lib()])
        self.rejects(UNSUPPORTED, app(extra_sections=[(0x80000001, 1, 1, b"x")]), [lib()])
        self.rejects(UNSUPPORTED, app(call_abi=1), [lib()])
        self.rejects(FORMAT, app(extra_sections=[(13, 0, 4, b"12345")]), [lib()])  # size % entry_size

    def patched(self, patch):
        image = app()
        patch(image)
        return image

    def test_malformed_files(self):
        def section(image, kind, field, value):
            at = 32
            while image.get32(at) != kind:
                at += 24
            image.put32(at + 4 * field, value)

        cases = {
            "overlap": lambda im: section(im, wax4.STRINGS, 2, im.get32(32 + 8)),
            "offset overflow": lambda im: section(im, wax4.STRINGS, 2, 0xFFFFFFFC),
            "count overflow": lambda im: section(im, wax4.RELOCS, 5, 0x20000002),
            "unaligned": lambda im: section(im, wax4.STRINGS, 2, im.layout[wax4.STRINGS] + 1),
            "not REQUIRED": lambda im: section(im, wax4.RELOCS, 1, 0),
            "entry size": lambda im: section(im, wax4.RELOCS, 4, 4),
            "padding": lambda im: im.data.__setitem__(
                im.layout[wax4.STRINGS] + len(b"\0app\0foundation\0a\0f\0fn(u32)->u32\0v\0"), 1),
            "payload on a table": lambda im: im.put32(im.layout[wax4.SEGMENTS] + 8, im.layout[wax4.INFO]),
            "file size": lambda im: im.put32(16, len(im.data) - 4),
        }
        for name, patch in cases.items():
            with self.subTest(name):
                self.rejects(FORMAT, self.patched(patch), [lib()])
        self.rejects(FORMAT, bytes(app().data)[:-4], [lib()])
        self.rejects(RESOURCE_LIMIT, app(data=Segment(b"", 0x20000000, codec=0)), [lib()])

    def test_relocations(self):
        good = [Reloc(0, RELOC_IMPORT, 0), Reloc(4, RELOC_IMPORT, 1)]
        for name, relocs in {
            "outside DATA": good + [Reloc(16, RELOC_DATA)],
            "unaligned": good + [Reloc(10, RELOC_DATA)],
            "order": good[::-1],
            "twice": [good[0], good[0], good[1]],
            "kind": good + [Reloc(8, 4)],
            "index on DATA": good + [Reloc(8, RELOC_DATA, 1)],
            "import index": good + [Reloc(8, RELOC_IMPORT, 2)],
            "unused import": good[:1],
        }.items():
            with self.subTest(name):
                self.rejects(FORMAT, app(relocs=relocs), [lib()])
        # Addends, seen when loading.
        self.rejects(FORMAT, app(data=Segment(words(4, 0), 16)), [lib()])  # on a function import
        self.rejects(FORMAT, app(data=Segment(words(0, 0, 65), 16), relocs=good + [Reloc(8, RELOC_TEXT)]), [lib()])
        self.rejects(FORMAT, app(data=Segment(words(0, 0, 17), 16), relocs=good + [Reloc(8, RELOC_DATA)]), [lib()])

    def test_descriptors(self):
        function = [Export("f", FUNCTION, DATA, 0, 8, SIG)]
        exe = app(imports=[Import(0, "f", FUNCTION, 0, SIG)], relocs=[Reloc(0, RELOC_IMPORT, 0)])
        # Refused from the tables alone: not a provider at all.
        for name, library in {
            "no relocations": lib(exports=function, relocs=[]),
            "wrong kinds": lib(exports=function, relocs=[Reloc(0, RELOC_DATA), Reloc(4, RELOC_DATA)]),
            "in TEXT": lib(exports=[Export("f", FUNCTION, TEXT, 0, 8, SIG)]),
        }.items():
            with self.subTest(name):
                self.rejects(DEPENDENCY_MISSING, exe, [library])
        # The addends, seen when loading.
        for name, library in {
            "code past TEXT": lib(exports=function, data=Segment(words(64, 0, 8), 32)),
            "code unaligned": lib(exports=function, data=Segment(words(6, 0, 8), 32)),
            "DATA addend": lib(exports=function, data=Segment(words(8, 4, 8), 32)),
        }.items():
            with self.subTest(name):
                self.rejects(FORMAT, exe, [library])
        for kind in ("init", "fini"):
            self.rejects(FORMAT, app(**{kind: [0]}), [lib()])  # not a descriptor

    def test_signatures(self):
        for signature in ("fn(i8,u8,i16,u16,i32,u32,i64,u64,f32,f64,ptr,fnptr)->void", "fn(ptr,...)->f64"):
            library = lib(exports=[Export("f", FUNCTION, DATA, 0, 8, signature)])
            self.load(app(imports=[Import(0, "f", FUNCTION, 0, signature)], relocs=[Reloc(0, RELOC_IMPORT, 0)]),
                      [library])
        for signature in ("fn(...)->void", "fn(i32,)->void", "fn(void)->void", "fn(i32,...,i32)->void",
                          "fn()->float", "fn()->i32 "):
            with self.subTest(signature):
                library = lib(exports=[Export("f", FUNCTION, DATA, 0, 8, signature)])
                self.rejects(DEPENDENCY_MISSING, app(), [library])  # no valid provider

    def test_older_versions_refuse(self):
        # A v4 file with its version rewritten is not a v2 or v3 image.
        for version in (2, 3):
            image = app()
            image.data[5] = version
            self.assertIn(self.plan(image, [lib()]).error, (FORMAT, UNSUPPORTED))


if __name__ == "__main__":
    unittest.main()
