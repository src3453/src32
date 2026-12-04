"""libgui: the immediate-mode core on the host.

Run python -m unittest discover -s foundation/tests/libgui -v (host C compiler required).
"""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(HERE.parent / 'shell'))
import test_shell


class HostTests(unittest.TestCase):
    def test_core(self):
        cc = os.environ.get('HOST_CC') or shutil.which('cc') or shutil.which('gcc') or shutil.which('clang')
        if not cc:
            self.skipTest('host C compiler required')
        with tempfile.TemporaryDirectory(prefix='libgui-host-') as directory:
            exe = Path(directory) / ('host.exe' if os.name == 'nt' else 'host')
            subprocess.run([cc, '-std=c99', '-Wall', '-Wextra', '-O1', '-I', str(ROOT / 'foundation/include'),
                            str(HERE / 'host.c'), str(ROOT / 'foundation/lib/gui/gui.c'), '-o', str(exe)],
                           check=True, capture_output=True, text=True, timeout=120)
            result = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn('libgui host passed', result.stdout)


class GuestTests(unittest.TestCase):
    """The WAL "gui" in Foundation; the shell harness builds the disk with /lib/gui.1.wal."""

    @classmethod
    def setUpClass(cls):
        test_shell.ShellTests.setUpClass.__func__(cls)
        guest = cls.work / 'libguicheck.wax'
        command = [sys.executable, str(ROOT / 'tools/llvm-src32/driver.py'), str(HERE / 'guest.c'),
                   '-I', str(ROOT / 'foundation/include'), '-I', str(ROOT / 'sdk/cpt32/include'),
                   '-O1', '--wax3', '--page-align', '--image-id', 'test.libgui',
                   '--import-wal', str(cls.work / 'root/lib/fnd.1.wal'),
                   '--import-wal', str(cls.work / 'root/lib/gui.1.wal'),
                   '--origin', '0x800000', '--stack-top', '0xC00000', '-o', str(guest)]
        if os.environ.get('CLANG'):
            command += ['--clang', os.environ['CLANG']]
        subprocess.run(command, check=True, capture_output=True, text=True, timeout=120)
        volume = test_shell.fs2.Volume(bytearray(cls.disk))
        volume.put('/bin/libguicheck.wax', guest.read_bytes(), mode=0x3D)
        cls.disk = bytes(volume.img)

    @classmethod
    def tearDownClass(cls):
        test_shell.ShellTests.tearDownClass.__func__(cls)

    def run_guest(self, *batches, cpu='cached', pixels=(), frames=660, running=False):
        run = self.work / self.id().split('.')[-1]
        run.mkdir()
        (run / 'disk.img').write_bytes(self.disk)
        (run / 'config.yaml').write_text(
            'memory:\n  ram_mib: 16\n  vram_mib: 4\n'
            'disk:\n  - slot: 0\n    type: hdd\n    image: disk.img\n    read_only: false\n', encoding='utf-8')
        command = [str(self.harness), str(self.image), '42', '--frames', str(frames), '--dump-pcg',
                   '--cpu', os.environ.get('FOUNDATION_TEST_CPU', cpu)]
        for i, batch in enumerate(batches):
            command += ['--type', f'{30 + i * 40}={batch}']
        if running: command += ['--allow-running']
        for x, y, rgb in pixels: command += ['--expect-pixel', f'{x}:{y}={rgb:#x}']
        result = subprocess.run(command, cwd=run, capture_output=True, text=True,
                                encoding='utf-8', errors='replace', timeout=600)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return result.stdout

    def test_wal_calls(self):
        text = self.run_guest('libguicheck\\n', 'echo status=$?\\n')
        self.assertIn('libgui passed', text)
        self.assertIn('status=0', text)

    # The UI sits at (100, 100); the button is (10, 30, 32, 24) in it. Colors: bg black,
    # panel 0x505050, hot 0x0080FF, active 0xFF8000, border 0xC8C800.
    def test_hover_redraws_only_the_button(self):
        self.run_guest('libguicheck h\\n', frames=400, running=True, pixels=[
            (100 + 300 - 100, 100 + 80, 0), (100 + 14, 100 + 35, 0x0080FF), (100 + 10, 100 + 30, 0xC8C800),
            (100 + 200, 100 + 40, 0), (100 + 14, 100 + 62, 0x505050), (0, 0, 0), (639, 479, 0)])

    def test_press_shows_the_active_color(self):
        self.run_guest('libguicheck a\\n', frames=400, running=True, pixels=[
            (100 + 14, 100 + 35, 0xFF8000), (100 + 10, 100 + 30, 0xC8C800)])


if __name__ == '__main__':
    unittest.main()
