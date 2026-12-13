"""/dev/vpu command filtering and drawing (doc/spec_CGE.md 12.4, spec_Foundation_API.md 9.9).

Run python -m unittest discover -s foundation/tests/vpu -v, also with FND_MM=nommu.
The guest (guest.c) runs in the real shell; `vpucheck t` holds the stream open so the
flat triangle can be checked on the display.
"""
import os
from pathlib import Path
import subprocess
import sys
import unittest

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(HERE.parent / 'shell'))
import test_shell


class VpuTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        test_shell.ShellTests.setUpClass.__func__(cls)
        guest = cls.work / 'vpucheck.wax'
        command = [sys.executable, str(ROOT / 'tools/llvm-src32/driver.py'), str(HERE / 'guest.c'),
                   '-I', str(ROOT / 'foundation/include'), '-I', str(ROOT / 'sdk/cpt32/include'),
                   '-O1', '--wax4', '--image-id', 'test.vpu',
                   '--import-wal', str(cls.work / 'root/lib/fnd.1.wal'),
                   '-o', str(guest)]
        if os.environ.get('CLANG'):
            command += ['--clang', os.environ['CLANG']]
        subprocess.run(command, check=True, capture_output=True, text=True, timeout=120)
        volume = test_shell.fs2.Volume(bytearray(cls.disk))
        volume.put('/bin/vpucheck.wax', guest.read_bytes(), mode=0x3D)
        cls.disk = bytes(volume.img)

    @classmethod
    def tearDownClass(cls):
        test_shell.ShellTests.tearDownClass.__func__(cls)

    def run_guest(self, *batches, cpu='cached', pixels=(), frames=660, running=False):
        run = self.work / self.id().split('.')[-1]
        run.mkdir()
        (run / 'disk.img').write_bytes(self.disk)
        (run / 'config.yaml').write_text(
            'memory:\n  ram_mib: 16\n  vram_mib: 8\n'
            'disk:\n  - slot: 0\n    type: hdd\n    image: disk.img\n    read_only: false\n', encoding='utf-8')
        command = [str(self.harness), str(self.image), '42', '--frames', str(frames), '--dump-pcg',
                   '--cpu', os.environ.get('FOUNDATION_TEST_CPU', cpu)]
        for i, batch in enumerate(batches):
            command += ['--type', f'{30 + i * 40}={batch}']
        if running: command += ['--allow-running']
        for x, y, rgb in pixels: command += ['--expect-pixel', f'{x}:{y}={rgb:#x}']
        result = subprocess.run(command, cwd=run, capture_output=True, text=True,
                                encoding='utf-8', errors='replace', timeout=900)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return result.stdout

    def test_operations_and_filtering(self):
        text = self.run_guest('vpucheck\\n', 'echo status=$?\\n')
        self.assertIn('vpu passed', text)
        self.assertIn('status=0', text)

    def test_flat_triangle_reaches_the_display(self):
        # The triangle covers (0,0)-(319,0)-(0,239) in red; the VPU is on GP 7.
        self.run_guest('vpucheck t\\n', frames=200, running=True,
                       pixels=[(50, 50, 0xFF0000), (100, 100, 0xFF0000), (200, 100, 0)])

    def test_hidden_buffer_is_not_shown(self):
        # 'd' draws blue into the hidden buffer: the red triangle stays on screen.
        self.run_guest('vpucheck d\\n', frames=200, running=True,
                       pixels=[(10, 10, 0xFF0000), (100, 100, 0xFF0000)])

    def test_flip_shows_the_hidden_buffer(self):
        # 'f' flips: the blue triangle on the cleared (transparent) second buffer.
        self.run_guest('vpucheck f\\n', frames=200, running=True,
                       pixels=[(10, 10, 0x0000FF), (100, 100, 0)])

    def test_v2_draw_from_the_heap(self):
        # 'v' draws a VPU v2 triangle whose vertices are in the client heap:
        # green over the upper left half of the 320x240 plane. Then a CLEAR
        # through VPU_SET_RECT paints only the bottom right 80x60 red.
        self.run_guest('vpucheck v\\n', frames=200, running=True,
                       pixels=[(20, 20, 0x00FF00), (150, 50, 0x00FF00), (300, 220, 0xFF0000),
                               (239, 220, 0), (300, 179, 0)])


if __name__ == '__main__':
    unittest.main()
