"""/bin/objview and libobj (WAL "obj") in the real shell, with the sample models
of examples/foundation-objview. The picture is checked by colour counts.

Run python -m unittest discover -s foundation/tests/objview -v, also with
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
sys.path.insert(0, str(ROOT / 'examples/foundation-objview'))
import make_sample  # noqa: E402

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
# boot/build.py leaves the PBR view out of builds without an MMU.
PBR = os.environ.get('FND_MM') not in ('nommu', 'slot')

# A quad with negative indices and v//vn corners, then a library and a texture
# that do not exist.
QUAD = b"""mtllib gone.mtl
v -1 -1 0
v 1 -1 0
v 1 1 0\r
v -1 1 0 # a comment
vn 0 0 1e0
f -4//1 -3//1 -2//1 -1//1
"""
NO_TEXTURE = b"mtllib lost.mtl\nusemtl a\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n"
LOST_MTL = b"newmtl a\nKd 1 0 0\nmap_Kd -clamp on lost.png\n"
BAD_INDEX = b"v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 4\n"


@unittest.skipUnless(CLANG and find_testbench(), 'Clang and src32_testbench required')
class ObjviewTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix='foundation-objview-')
        cls.work = Path(cls.temp.name)
        files = cls.work / 'files'
        make_sample.write(files)
        for name, data in (('quad.obj', QUAD), ('lost.obj', NO_TEXTURE), ('lost.mtl', LOST_MTL),
                           ('bad.obj', BAD_INDEX)):
            (files / name).write_bytes(data)
        result = subprocess.run(
            [sys.executable, str(ROOT / 'foundation/boot/build.py'), str(cls.work / 'image'),
             '--clang', CLANG, '--commands', 'objview', '--libs', 'stb,obj,gl', '--root', str(files),
             '--stop-ticks', str(STOP_TICKS)],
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

    def count(self, pixels, test):
        return sum(1 for r, g, b in pixels if test(r, g, b))

    def assert_crate(self, pixels):
        area = len(pixels)
        # The texture's red and blue halves, and the Kd colour of the top face.
        self.assertGreater(self.count(pixels, lambda r, g, b: r > 2 * g and r > 2 * b), area // 50)
        self.assertGreater(self.count(pixels, lambda r, g, b: b > 2 * r and b > 2 * g), area // 50)
        self.assertGreater(self.count(pixels, lambda r, g, b: g > r + 40 and g > b + 30), area // 50)

    def test_textured_model(self):
        _, size, pixels = self.run_shell((30, 'objview -n /crate.obj\\n'), frames=400)
        self.assertEqual(size, (320, 240))
        self.assert_crate(pixels)

    @unittest.skipUnless(PBR, 'no PBR view without an MMU')
    def test_pbr_maps(self):
        _, _, pixels = self.run_shell((30, 'objview -n /plates.obj\\n'), frames=900)
        area = len(pixels)
        # Blue lacquer and gold plates, from map_Kd and the metallic map.
        self.assertGreater(self.count(pixels, lambda r, g, b: b > r + 60), area // 100)
        self.assertGreater(self.count(pixels, lambda r, g, b: r > b + 30 and g > b + 20), area // 100)
        # The smooth lacquer has highlights.
        self.assertGreater(self.count(pixels, lambda r, g, b: min(r, g, b) > 170), 5)

    def test_vpu_lighting_options(self):
        for option in ('-g', '-f'):
            _, size, pixels = self.run_shell((30, f'objview {option} -n /crate.obj\\n'), frames=400)
            self.assertEqual(size, (320, 240))
            self.assert_crate(pixels)
            # Full Kd green on the top face: not tone mapped.
            self.assertGreater(self.count(pixels, lambda r, g, b: g > 2 * r and g > b + 40), len(pixels) // 50)

    def test_high_resolution(self):
        _, size, pixels = self.run_shell((30, 'objview -h -n /crate.obj\\n'), frames=500)
        self.assertEqual(size, (640, 480))
        self.assert_crate(pixels)

    def test_quit_restores_the_console(self):
        text, size, _ = self.run_shell((30, 'objview -s /torus.obj\\n'), (500, 'q'), (600, 'objview\\n'))
        self.assertEqual(size, (640, 240))
        self.assertIn('usage: objview', text)
        self.assertNotIn('objview: ', text.replace('usage: objview', ''))

    def test_missing_files_are_reported_after_the_view(self):
        text, _, _ = self.run_shell((30, 'objview /quad.obj\\n'), (300, 'q'))
        self.assertIn('objview: /gone.mtl: not found', text)
        text, _, _ = self.run_shell((30, 'objview /lost.obj\\n'), (300, 'q'))
        self.assertIn('objview: /lost.png: not found', text)

    def test_load_errors(self):
        text, _, _ = self.run_shell((30, 'objview /none.obj\\n'), (200, 'objview /bad.obj\\n'),
                                    (300, 'objview /crate.mtl\\n'), frames=500)
        self.assertIn('objview: /none.obj: not found', text)
        self.assertIn('objview: /bad.obj:4: bad format', text)
        self.assertIn('objview: /crate.mtl: bad format', text)


if __name__ == '__main__':
    unittest.main()
