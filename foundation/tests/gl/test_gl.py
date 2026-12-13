"""libgl (WAL "gl", OpenGL 1.1 on the VPU v2) through /bin/gldemo in the real
shell (doc/spec_Foundation_gl.md). gldemo -t draws a fixed picture whose
pixels are checked here.

Run python -m unittest discover -s foundation/tests/gl -v, also with
FND_MM=nommu. Needs Clang (CLANG overrides) and src32_testbench.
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
EXE = '.exe' if os.name == 'nt' else ''
STOP_TICKS = 3000


def find_testbench():
    explicit = os.environ.get('SRC32_TESTBENCH')
    if explicit:
        return Path(explicit).resolve()
    for profile in ('release', 'debug'):
        candidate = ROOT / 'target' / profile / ('src32_testbench' + EXE)
        if candidate.is_file():
            return candidate
    return None


CLANG = os.environ.get('CLANG') or shutil.which('clang')


def screen(x, y):
    """GL window coordinates (y up) of gldemo -t to a row-major index of the 320x240 dump."""
    return (239 - y) * 320 + x


@unittest.skipUnless(CLANG and find_testbench(), 'Clang and src32_testbench required')
class GlTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix='foundation-gl-')
        cls.work = Path(cls.temp.name)
        result = subprocess.run(
            [sys.executable, str(ROOT / 'foundation/boot/build.py'), str(cls.work / 'image'),
             '--clang', CLANG, '--commands', 'gldemo,pbrdemo', '--libs', 'gl', '--stop-ticks', str(STOP_TICKS)],
            capture_output=True, text=True, encoding='utf-8', errors='replace', timeout=900)
        if result.returncode:
            raise RuntimeError(result.stdout + result.stderr)

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def run_shell(self, *typed, frames=900):
        """typed = (frame, line) pairs. Returns the PCG text, the framebuffer size and its pixels."""
        run = Path(tempfile.mkdtemp(dir=self.work))
        shutil.copyfile(self.work / 'image/foundation.img', run / 'disk.img')
        (run / 'config.yaml').write_text(
            'memory:\n  ram_mib: 16\n  vram_mib: 8\n'
            'disk:\n  - slot: 0\n    type: hdd\n    image: disk.img\n    read_only: false\n', encoding='utf-8')
        command = [str(find_testbench()), str(self.work / 'image/foundation.wax'), '42', '--allow-running',
                   '--cpu', os.environ.get('FOUNDATION_TEST_CPU', 'cached'), '--frames', str(frames),
                   '--dump-pcg', '--dump-framebuffer', 'screen.ppm']
        for frame, line in typed:
            command += ['--type', f'{frame}={line}']
        result = subprocess.run(command, cwd=run, capture_output=True, text=True, encoding='utf-8',
                                errors='replace', timeout=900)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        magic, size, _, pixels = (run / 'screen.ppm').read_bytes().split(b'\n', 3)
        self.assertEqual(magic, b'P6')
        width, height = map(int, size.split())
        rows = [tuple(pixels[i:i + 3]) for i in range(0, len(pixels), 3)]
        return result.stdout[result.stdout.find('PCG SCREEN BEGIN'):], (width, height), rows

    def assertColor(self, pixels, x, y, expected, tolerance=12):
        actual = pixels[screen(x, y)]
        self.assertTrue(all(abs(a - e) <= tolerance for a, e in zip(actual, expected)),
                        f'pixel ({x}, {y}) is {actual}, expected {expected}')

    def test_test_picture(self):
        text, size, pixels = self.run_shell((30, 'gldemo -t\\n'), frames=500)
        self.assertIn('gldemo: ok', text)
        self.assertEqual(size, (320, 240))
        background = (0, 0, 64)
        self.assertColor(pixels, 12, 120, background, tolerance=0)  # RGB888: no dither
        # A red square from a display list; a blue one behind it, drawn later.
        self.assertColor(pixels, 40, 160, (255, 0, 0))
        self.assertColor(pixels, 80, 170, (255, 0, 0))
        self.assertColor(pixels, 120, 130, (0, 0, 255))
        # Yellow at alpha 0.5 blended over the red.
        self.assertColor(pixels, 40, 210, (255, 128, 0), tolerance=16)
        # The alpha test removed the faint magenta square.
        self.assertColor(pixels, 170, 40, background)
        # A 2x2 nearest texture from a vertex array: t = 0 is the first row.
        self.assertColor(pixels, 235, 45, (255, 255, 255))
        self.assertColor(pixels, 285, 45, (255, 0, 0))
        self.assertColor(pixels, 235, 95, (0, 255, 0))
        self.assertColor(pixels, 285, 95, (0, 0, 255))
        # 3-pixel green lines along the edges, and a 6-pixel white point.
        self.assertColor(pixels, 160, 5, (0, 255, 0))
        self.assertColor(pixels, 5, 120, (0, 255, 0))
        self.assertColor(pixels, 260, 200, (255, 255, 255))
        # The lit cube fills the middle of its 80x80 viewport at (150, 130):
        # three visible faces, each one shade under the directional light, and
        # nothing of it is drawn outside the viewport.
        inside = {pixels[screen(x, y)] for x in range(155, 225, 3) for y in range(135, 205, 3)}
        self.assertNotIn(background, {pixels[screen(190, 170)]})
        self.assertGreaterEqual(len(inside - {background}), 3)
        for x, y in ((146, 170), (234, 170), (190, 126), (190, 214)):
            self.assertColor(pixels, x, y, background, tolerance=0)

    def test_shader_picture(self):
        text, size, pixels = self.run_shell((30, 'gldemo -s\\n'), frames=600)
        self.assertIn('gldemo: ok', text)
        self.assertEqual(size, (320, 240))
        background = (0, 0, 64)
        self.assertColor(pixels, 12, 120, background, tolerance=0)
        # Uniform-tinted squares with a depth test, and a blended indexed one.
        self.assertColor(pixels, 40, 160, (255, 0, 0))
        self.assertColor(pixels, 80, 170, (255, 0, 0))
        self.assertColor(pixels, 120, 130, (0, 255, 0))
        self.assertColor(pixels, 40, 210, (255, 128, 0), tolerance=16)
        # A texture on unit 1: the blue texel was discarded.
        self.assertColor(pixels, 235, 45, (255, 255, 255))
        self.assertColor(pixels, 285, 45, (255, 0, 0))
        self.assertColor(pixels, 235, 95, (0, 255, 0))
        self.assertColor(pixels, 285, 95, background)
        # gl_FragCoord and an unrolled loop: one more step every 10 pixels.
        for x, red in ((185, 64), (195, 128), (205, 191), (215, 255)):
            self.assertColor(pixels, x, 185, (red, 0, 255), tolerance=4)
            self.assertColor(pixels, x, 210, (red, 255, 255), tolerance=4)
        # Per-pixel lighting: brightest where the normal faces the light.
        middle, side = pixels[screen(70, 50)], pixels[screen(25, 50)]
        self.assertGreater(middle[0], 230)
        self.assertLess(side[0], 40)
        self.assertGreater(side[2], 40)
        # The fixed function still works afterwards.
        self.assertColor(pixels, 170, 40, (255, 0, 255))

    def test_pbr_chart(self):
        text, size, pixels = self.run_shell((30, 'pbrdemo -t\\n'), frames=700)
        self.assertIn('pbrdemo: ok', text)
        self.assertEqual(size, (320, 240))
        background = pixels[screen(5, 5)]
        # Ball centres: columns roughness 0.1 to 0.9, rows gold, silver, red.
        columns = [40 + 60 * i for i in range(5)]
        gold, silver, red = ([pixels[screen(x, y)] for x in columns] for y in (187, 120, 53))
        for row in (gold, silver, red):
            self.assertNotIn(background, row)
        for r, g, b in gold:
            self.assertGreater(r, b + 20)
        for r, g, b in red:
            self.assertGreater(r, 2 * g)
        # A smooth ball has a small bright highlight, a rough one does not.
        def brightest(column):
            return max(sum(pixels[screen(x, y)]) for x in range(column - 25, column + 26)
                       for y in range(95, 146))
        self.assertGreater(brightest(columns[0]), brightest(columns[4]))

    def test_animation_and_quit_restore_the_console(self):
        text, size, pixels = self.run_shell((30, 'gldemo\\n'), (400, 'q'), (500, 'gldemo -x\\n'), frames=600)
        self.assertEqual(size, (640, 240))
        self.assertIn('usage: gldemo', text)
        self.assertNotIn('gldemo: /dev/vpu', text)

    def test_spinning_cube(self):
        _, size, pixels = self.run_shell((30, 'gldemo\\n'), frames=400)
        self.assertEqual(size, (320, 240))
        fog = (13, 13, 38)
        centre = {pixels[screen(x, y)] for x in range(140, 180, 4) for y in range(100, 140, 4)}
        self.assertGreater(len(centre), 4)  # texture, lighting and fog give many shades
        self.assertColor(pixels, 5, 5, fog, tolerance=3)

    def test_high_resolution_without_room_for_two_buffers(self):
        # 640x480 with 8 MiB of VRAM: no second buffer, so gldemo draws single-buffered.
        _, size, pixels = self.run_shell((30, 'gldemo -h\\n'), frames=500)
        self.assertEqual(size, (640, 480))
        centre = {pixels[(240 - y) * 640 + 320 + x] for x in range(-40, 40, 8) for y in range(-40, 40, 8)}
        self.assertGreater(len(centre), 4)
        self.assertEqual(pixels[5 * 640 + 5], (13, 13, 38))


if __name__ == '__main__':
    unittest.main()
