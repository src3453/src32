"""The listing of /bin/disasm assembles back to the same bytes.

Builds foundation/bin/disasm_core.h for the host, disassembles images made by
the assembler and random bytes, and assembles the listings with tools/asm.

    python -m unittest discover -s foundation/tests/cc -p test_disasm.py
"""
import os
from pathlib import Path
import random
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(ROOT / 'tools/asm'))
sys.path.insert(0, str(ROOT / 'tools/wax'))
from asm import Assembler  # noqa: E402
import wax  # noqa: E402

PROGRAM = """
start:
    LDIH R1, 0x0012
    LDIL R1, 0x3456
    ADD R1, R2, R3
    FADD R1, R2, R3
    FSUB R1, R2, R3
    FMUL R1, R2, R3
    FDIV R1, R2, R3
    FABS R4, R5
    FNEG R4, R5
    FSQRT R4, R5
    FFTS R4, R5
    FSTF R4, R5
    FFTU R4, R5
    FUTF R4, R5
    FEQ R6, R7, R8
    FLT R6, R7, R8
    FLE R6, R7, R8
    FMAD R31, R30, R29, R28
    FMAX R9, R10, R11
    FMIN R9, R10, R11
    CAS R3, [R1], R4, R5
    ASWAP R3, [R1], R2
    AADD R3, [R1], R2
    FENCE
    ADDI R28, R28, -8
    LD R5, [R29 - 4]
    ST [R28], R5
    STB [R28 + 1], R5
    LDH R6, [R28 + 2]
    BEQ R1, R0, start
    BNE R1, R2, forward
    JAL start
    SYSCALL 17
    SYSCALL 1, 2
    MFSR R1, STATUS
    MTSR RGN3_END, R4
    IRET
    JR R31
    JMPS short
short:
    S.MOV R1, R31
    S.ADD R2, R3, R4
    S.ADDI R5, -1
    S.LD R6, R7
    S.ST R8, R9
    S.BZ R1, short
    S.BNZ R2, short
    S.JR R31
    S.JAL short
    S.LDI R3, 0xFE
    S.RET
forward:
    CPUID
    NOP
    HALT
"""


def host_cc():
    for name in (os.environ.get('CC'), os.environ.get('CLANG'), 'clang', 'gcc', 'cc',
                 r'C:\Program Files\LLVM\bin\clang.exe'):
        if name and shutil.which(name):
            return name
    return None


def assemble(text, sparse=False):
    assembler = Assembler(strip=True, sparse=sparse)
    output = assembler.assemble(text)
    return assembler, output


class DisassemblerTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        compiler = host_cc()
        if not compiler:
            raise unittest.SkipTest('no host C compiler')
        cls.temp = tempfile.TemporaryDirectory(prefix='disasm-')
        cls.work = Path(cls.temp.name)
        cls.tool = cls.work / 'disasm_host.exe'
        subprocess.run([compiler, '-O1', '-D_CRT_SECURE_NO_WARNINGS', '-o', str(cls.tool),
                        str(HERE / 'disasm_host.c')], check=True, capture_output=True)

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def listing(self, data, mode='raw', base=0):
        path = self.work / 'input.bin'
        path.write_bytes(data)
        return subprocess.run([str(self.tool), mode, hex(base), str(path)], check=True,
                              capture_output=True, text=True).stdout

    def test_every_instruction_form_round_trips(self):
        _, image = assemble(PROGRAM)
        text = self.listing(image)
        self.assertEqual(assemble(text)[1], image, text)
        self.assertNotIn('.DB', text)
        self.assertIn('BEQ R1, R0, L_00000000', text)

    def test_random_bytes_round_trip(self):
        source = random.Random(1)
        for base in (0, 0x00800000):
            data = bytes(source.getrandbits(8) for _ in range(20000)) + b'\x01\x02\x03'
            text = self.listing(data, base=base)
            self.assertEqual(assemble(text)[1], data)

    def test_protected_wax_round_trips(self):
        source = ('.PROTECTED 0x00C00000, 0x00040000\n.PERM rx\n.ORG 0x00800000\n' + PROGRAM +
                  '.PERM rw\n.ORG 0x00900000\n    .DB 1, 2, 3, 4\n    .ZERO 100\n    .DB 5\n')
        assembler, _ = assemble(source, sparse=True)
        image = wax.pack(assembler.image_base, 0, assembler.protected_blocks(),
                         protection=assembler.protection)
        text = self.listing(image, 'wax2')
        again, _ = assemble(text, sparse=True)
        self.assertEqual(wax.pack(again.image_base, 0, again.protected_blocks(),
                                  protection=again.protection), image, text)


if __name__ == '__main__':
    unittest.main()
