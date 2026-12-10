"""Tests for the VPU v2 shader assembler and the transcendental tables.

    python -m unittest discover -s tools/vpu
"""
from pathlib import Path
import subprocess
import sys
import unittest

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import vpuasm  # noqa: E402


class AssemblerTests(unittest.TestCase):
    def test_fixture_is_current_and_round_trips(self):
        stage, words = vpuasm.assemble((HERE / 'fixtures/sample.fsh').read_text(encoding='utf-8'))
        expected = [int(x, 16) for x in (HERE / 'fixtures/sample.hex').read_text().split()]
        self.assertEqual([stage, len(words) // 4] + words, expected)
        text = vpuasm.disassemble(stage, words)
        self.assertEqual(vpuasm.assemble(text), (stage, words))

    def test_encoding_fields(self):
        stage, words = vpuasm.assemble('.vs\nmov_sat o0.xw, -|c7.zyxw|\nmov o0.yz, v15.y\n')
        self.assertEqual(stage, 0)
        # MOV, sat, bank o, index 0, mask x=bit3 w=bit0
        self.assertEqual(words[0], 0x01 << 24 | 1 << 9 | 3 << 22 | 0b1001 << 10)
        self.assertEqual(words[1], 1 << 30 | 7 << 22 | 0b10_01_00_11 << 14 | 1 << 13 | 1 << 12)
        self.assertEqual(words[5], 15 << 22 | 0b01_01_01_01 << 14)

    def test_rejects_what_the_vpu_rejects(self):
        bad = [
            '.vs\nmov o0.xyz, v0\n',               # o0 not fully written
            '.vs\ntex o0, v0, s0\n',               # FS-only
            '.fs\ntex o0, v0, s4\n',               # sampler range
            '.fs\nmov o0, v9\n',                   # FS has v0..v8
            '.fs\nmov o2, v0\nmov o0, v0\n',       # FS has o0..o1
            '.vs\nmov o0, o1\n',                   # outputs are write-only
            '.vs\nmov v0, v1\nmov o0, v0\n',       # inputs are read-only
            '.vs\nend\nmov o0, v0\n',              # END must be last
            '.vs\n' + 'nop\n' * 128 + 'mov o0, v0\n',
            '.fs\n' + 'nop\n' * 64 + 'mov o0, v0\n',
            '.fs\n' + 'tex r0, v1, s0\n' * 9 + 'mov o0, r0\n',
            '.vs\nmov o0.yx, v0\n',                # mask order
            '.vs\nadd o0, v0\n',                   # arity
        ]
        for text in bad:
            with self.subTest(text=text[:40]):
                with self.assertRaises(vpuasm.AsmError):
                    vpuasm.assemble(text)
        vpuasm.assemble('.vs\n' + 'nop\n' * 127 + 'mov o0, v0\n')
        vpuasm.assemble('.fs\n' + 'tex r0, v1, s0\n' * 8 + 'mov o0, r0\n')

    def test_v21_instructions_and_checks(self):
        text = ('.fs\nmad.h r0, v1, c0, r1\npk8 r1, v2\nmul8 r2, r0, r1\n'
                'up8 o0, r2\n')
        stage, words = vpuasm.assemble(text)
        self.assertEqual(stage, 1)
        self.assertTrue(words[0] >> 4 & 1)  # H flag
        self.assertEqual(vpuasm.assemble(vpuasm.disassemble(stage, words)), (stage, words))
        vpuasm.assemble('.vs\nmov.h o0, v0\n')
        vpuasm.assemble('.vs\nuph0 o0, v0\n')  # packed half unpack is allowed in the VS
        stage, words = vpuasm.assemble('.vs fp16\nmov o0, v0\n')
        self.assertEqual(stage, 0x10)
        self.assertEqual(vpuasm.assemble(vpuasm.disassemble(stage, words)), (stage, words))
        bad = [
            '.vs\npk8 r0, v0\nmov o0, v0\n',                 # colour-8 is FS-only
            '.fs\npadd.h r0, v1, v2\nmov o0, r0\n',          # H on packed
            '.fs\nmul8_sat r0, v1, v2\nmov o0, r0\n',        # colour-8 saturates already
            '.fs\nmul8 r0, -v1, v2\nmov o0, r0\n',           # no negate
            '.fs\nmul8 r0, |v1|, v2\nmov o0, r0\n',          # no abs
            '.fs\nmul8 o0, r0, r1\n',                        # colour-8 dst is r only
            '.fs\npmov o0, v1\n',                            # packed dst is r only
            '.fs\ntex8 r0, v1, s4\nmov o0, r0\n',            # sampler range
        ]
        for source in bad:
            with self.subTest(source=source[:40]):
                with self.assertRaises(vpuasm.AsmError):
                    vpuasm.assemble(source)

    def test_vsi2_control_flow(self):
        stage, words = vpuasm.assemble((HERE / 'fixtures/loop.fsh').read_text(encoding='utf-8'))
        expected = [int(x, 16) for x in (HERE / 'fixtures/loop.hex').read_text().split()]
        self.assertEqual([stage, len(words) // 4] + words, expected)
        self.assertEqual(stage, 0x101)
        self.assertEqual(vpuasm.assemble(vpuasm.disassemble(stage, words)), (stage, words))
        vpuasm.assemble('.fs vsi2 fp16\nmov o0, v1\n')
        vpuasm.assemble('.fs vsi2\nloop 255\nnop\nnop\nnop\nendloop\nmov o0, v1\nmov o0, v1\nnop\n')
        bad = [
            '.fs\nloop 2\nendloop\nmov o0, v1\n',                     # needs vsi2
            '.fs vsi2\nloop 0\nendloop\nmov o0, v1\n',
            '.fs vsi2\nloop 2\nmov o0, v1\n',                          # unclosed
            '.fs vsi2\nelse\nmov o0, v1\n',
            '.fs vsi2\nbrk\nmov o0, v1\n',                             # outside a loop
            '.fs vsi2\nif c0, c1\nendif\nmov o0, v1\n',               # no condition
            '.fs vsi2\nldc r0, r1, r2\nmov o0, v1\n',                  # table must be c
            '.fs vsi2\n' + 'loop 1\n' * 5 + 'endloop\n' * 5 + 'mov o0, v1\n',
            '.fs vsi2\nloop 33\ntex r0, v1, s0\nendloop\nmov o0, v1\n',
            '.fs vsi2\nloop 255\nnop\nnop\nnop\nendloop\nmov o0, v1\nmov o0, v1\nnop\nnop\n',
        ]
        for text in bad:
            with self.subTest(text=text[:40]):
                with self.assertRaises(vpuasm.AsmError):
                    vpuasm.assemble(text)

    def test_c_output(self):
        src = HERE / 'fixtures/sample.fsh'
        out = subprocess.run([sys.executable, str(HERE / 'vpuasm.py'), str(src), '--format', 'c'],
                             check=True, capture_output=True, text=True).stdout
        self.assertIn('0x00000011u, 0x00000006u', out)


class TableTests(unittest.TestCase):
    def test_generated_tables_are_current(self):
        result = subprocess.run([sys.executable, str(HERE / 'gen_tables.py'), '--check'], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == '__main__':
    unittest.main()
