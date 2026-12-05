"""rvemu（外部の riscv_em を組んだ RISC-V エミュレータ）を Foundation 上で動かす。

riscv_em は GPL-3.0 でリポジトリに含めないので、ソースの場所を環境変数で渡したときだけ走る。

    SRC32_RISCV_EM_SOURCE=/path/to/riscv_em SRC32_NEWLIB_SOURCE=/path/to/newlib-4.4.0.20231231 \\
        python -m unittest discover -s foundation/tests/rvemu -v

CLANG と SRC32_TESTBENCH で実行ファイルを指定できます。
"""
import os
from pathlib import Path
import struct
import subprocess
import sys
import unittest

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(HERE.parent / 'shell'))
import test_shell  # noqa: E402

RISCV_EM = os.environ.get('SRC32_RISCV_EM_SOURCE')
NEWLIB = os.environ.get('SRC32_NEWLIB_SOURCE')

# 0x80000000 に置く RV32I の小さなプログラム。UART へ "ABCDEFGCDBCDE" を出して自分へ飛び続ける。
# word で書いた値を byte で読み（ABCD）、halfword と byte の書込み（EFG）、halfword の読み（CD）、
# 整列していない word の読み（BCDE）で、big-endian の SRC32 上でもゲストが little-endian に見えることを確かめる。
GUEST = struct.pack('<31I', *(
    0x10000537, 0x00000597, 0x10058593, 0x44434637, 0x24160613, 0x00c5a023, 0x00004637, 0x64560613,
    0x00c59223, 0x04700613, 0x00c58323, 0x00000293, 0x00700313, 0x005586b3, 0x0006c603, 0x00c50023,
    0x00128293, 0xfe62c8e3, 0x0025d603, 0x00c50023, 0x00865613, 0x00c50023, 0x0015a603, 0x00400293,
    0x00c50023, 0x00865613, 0xfff28293, 0xfe029ae3, 0x00a00613, 0x00c50023, 0x0000006f))


@unittest.skipUnless(RISCV_EM and NEWLIB, 'SRC32_RISCV_EM_SOURCE と SRC32_NEWLIB_SOURCE が必要')
class RvemuTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        test_shell.ShellTests.setUpClass.__func__(cls)
        out = cls.work / 'rvemu'
        command = [sys.executable, str(ROOT / 'tools/riscvem/build.py'), '--riscv-em-source', RISCV_EM,
                   '--newlib-source', NEWLIB, '--fnd-wal', str(cls.work / 'root/lib/fnd.1.wal'), '--out', str(out)]
        if os.environ.get('CLANG'):
            command += ['--clang', os.environ['CLANG']]
        result = subprocess.run(command, capture_output=True, text=True, encoding='utf-8',
                                errors='replace', timeout=1800)
        if result.returncode:
            raise RuntimeError(result.stdout + result.stderr)
        volume = test_shell.fs2.Volume(bytearray(cls.disk))
        volume.put('/bin/rvemu.wax', (out / 'rvemu.wax').read_bytes(), mode=0x3D)
        volume.put('/guest.bin', GUEST, mode=0x24)
        cls.disk = bytes(volume.img)

    @classmethod
    def tearDownClass(cls):
        test_shell.ShellTests.tearDownClass.__func__(cls)

    def test_guest_is_little_endian(self):
        rows = test_shell.ShellTests.screen(self, 'rvemu -m 1 -n 2000 /guest.bin\\n')
        self.assertIn('ABCDEFGCDBCDE', rows)

    free_kib = test_shell.ShellTests.free_kib


if __name__ == '__main__':
    unittest.main()
