"""The pty service (doc/spec_Foundation_API.md §9.10) on src32_testbench.

guest.c opens /dev/ptmx and /dev/pty<n> from one process (plus forked children for the waiting paths and a
child whose stdio and console are the slave) and exits with the failing line number, or prints a
"pty guest passed" line. Run also with FND_MM=nommu.

    python -m unittest discover -s foundation/tests/pty -v
"""
import os
from pathlib import Path
import subprocess
import sys
import unittest

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(HERE.parent / 'shell'))
import test_shell  # noqa: E402


class PtyTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        test_shell.ShellTests.setUpClass.__func__(cls)
        guest = cls.work / 'ptycheck.wax'
        command = [sys.executable, str(ROOT / 'tools/llvm-src32/driver.py'), str(HERE / 'guest.c'),
                   '-I', str(ROOT / 'foundation/include'), '-I', str(ROOT / 'sdk/cpt32/include'),
                   '-O1', '--wax4', '--image-id', 'test.pty',
                   '--import-wal', str(cls.work / 'root/lib/fnd.1.wal'), '-o', str(guest)]
        if os.environ.get('CLANG'):
            command += ['--clang', os.environ['CLANG']]
        result = subprocess.run(command, capture_output=True, text=True, timeout=120)
        if result.returncode:
            raise RuntimeError(result.stdout + result.stderr)
        volume = test_shell.fs2.Volume(bytearray(cls.disk))
        volume.put('/bin/ptycheck.wax', guest.read_bytes(), mode=0x3D)
        cls.disk = bytes(volume.img)

    @classmethod
    def tearDownClass(cls):
        test_shell.ShellTests.tearDownClass.__func__(cls)

    def run_shell(self, *batches, spacing=120):
        run = self.work / f'{self.id().split(".")[-1]}'
        run.mkdir()
        (run / 'disk.img').write_bytes(self.disk)
        (run / 'config.yaml').write_text(
            'memory:\n  ram_mib: 16\n  vram_mib: 8\n'
            'disk:\n  - slot: 0\n    type: hdd\n    image: disk.img\n    read_only: false\n', encoding='utf-8')
        command = [str(self.harness), str(self.image), '42', '--frames', '660', '--dump-pcg',
                   '--cpu', os.environ.get('FOUNDATION_TEST_CPU', 'cached')]
        for i, batch in enumerate(batches):
            command += ['--type', f'{30 + i * spacing}={batch}']
        result = subprocess.run(command, cwd=run, capture_output=True, text=True,
                                encoding='utf-8', errors='replace', timeout=900)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return result.stdout

    def test_guest(self):
        text = self.run_shell('ptycheck\\n', 'echo status=$?\\n')
        self.assertIn('pty guest passed', text)
        self.assertIn('status=0', text)


if __name__ == '__main__':
    unittest.main()
