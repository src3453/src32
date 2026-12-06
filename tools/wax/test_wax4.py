"""The WAX/WAL v4 builder and reader (wax4.py, doc/spec_WAX_v4.md)."""
import random
import struct
import unittest

import wax4


class Wax4Tests(unittest.TestCase):
    def samples(self):
        rng = random.Random(4)
        yield b""
        yield b"a"
        yield b"ab" * 3
        yield bytes(1000)
        yield bytes(range(256)) * 4
        for length in (127, 128, 129, 130, 4097):
            yield bytes(rng.choice((0, 0, 0, 1, 255)) for _ in range(length))
            yield rng.randbytes(length)

    def test_codecs_round_trip(self):
        for data in self.samples():
            for codec in (wax4.CODEC_RLE, wax4.CODEC_LZMA):
                with self.subTest(codec=codec, length=len(data)):
                    self.assertEqual(wax4.decompress(codec, wax4.compress(codec, data)), data)

    def test_lzma_header(self):
        packed = wax4.lzma_compress(bytes(100000))
        self.assertEqual(struct.unpack_from("<BIQ", packed), (93, wax4.LZMA_DICTIONARY, 100000))

    def test_rle_rejects(self):
        for bad in (b"\x80\x00", b"\x01a", b"\xff"):
            with self.assertRaises(ValueError):
                wax4.rle_decompress(bad)

    def test_build_and_read(self):
        built = wax4.build(
            "wal", image_id="lib", abi_minor=2, text=wax4.Segment(bytes(64), codec=wax4.CODEC_LZMA),
            data=wax4.Segment(struct.pack(">II", 0x01020304, 0x05060708), 32, codec=wax4.CODEC_RLE),
            deps=[wax4.Dependency("fnd", 1, 3)], imports=[wax4.Import(0, "g", wax4.FUNCTION, 0, "fn()->void", 1)],
            exports=[wax4.Export("f", wax4.FUNCTION, wax4.DATA, 0, 8, "fn(i32,...)->f32")],
            relocs=[wax4.Reloc(0, wax4.RELOC_TEXT), wax4.Reloc(8, wax4.RELOC_IMPORT, 0)],
            init=[0], metadata={"app.name": "名前"})
        data = bytes(built.data)
        image = wax4.read(data)
        self.assertEqual((image.image_id, image.abi_major, image.abi_minor, image.call_abi), ("lib", 1, 2, 2))
        self.assertEqual(image.segment(wax4.TEXT).data, bytes(64))
        self.assertEqual(image.segment(wax4.TEXT).codec, wax4.CODEC_LZMA)
        # Too small to shrink: written uncompressed (spec §5.1).
        self.assertEqual(image.segment(wax4.DATA).codec, wax4.CODEC_NONE)
        self.assertEqual(image.segment(wax4.DATA).memory_size, 32)
        self.assertEqual([(d.library_id, d.min_minor) for d in image.deps], [("fnd", 3)])
        self.assertEqual([(i.name, i.flags) for i in image.imports], [("g", wax4.WEAK)])
        self.assertEqual([(r.offset, r.kind, r.index) for r in image.relocs], [(0, 1, 0), (8, 3, 0)])
        self.assertEqual((image.init, image.fini), ([0], []))
        self.assertEqual(image.metadata["app.name"].decode(), "名前")
        self.assertEqual(wax4.read_library(data).exports[0].signature, "fn(i32,...)->f32")

    def test_read_rejects(self):
        data = bytes(wax4.build("wax", image_id="a", text=wax4.Segment(bytes(4)), stack_size=8).data)
        for bad in (data[:-4], b"WAX\0\0\3" + data[6:], b""):
            with self.assertRaises(ValueError):
                wax4.read(bad)


if __name__ == "__main__":
    unittest.main()
