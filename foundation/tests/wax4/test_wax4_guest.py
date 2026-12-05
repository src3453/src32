"""WAX/WAL v4 (doc/spec_WAX_v4.md §14) from C on the Foundation kernel, with
uncompressed, RLE and LZMA segments.

    python -m unittest discover -s foundation/tests/wax4 -v

Needs Clang and src32_testbench (the shell harness builds the boot image);
FND_MM=nommu checks the physical-memory backend.
"""
import os
from pathlib import Path
import subprocess
import sys
import unittest

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(HERE.parent / 'shell'))
sys.path.insert(0, str(ROOT / 'tools/wax'))
import test_shell  # noqa: E402
import wax4  # noqa: E402

EXPORTS = """t4_counter object
t4_blob object
t4_pointer object
t4_sum fn()->i32
t4_name fn(i32)->ptr
t4_get fn()->fnptr
t4_self fn()->fnptr
t4_apply fn(fnptr,i32)->i32
t4_var fn(i32,...)->i32
t4_narrow fn(i8,u8,i16,u16)->i32
t4_wide fn(i64,f64)->i64
t4_float fn(f32,f32)->f32
t4_log fn()->ptr
t4_trace fn(i8)->void
t4_here fn()->i32
"""


class Wax4GuestTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        test_shell.ShellTests.setUpClass.__func__(cls)
        cls.fnd = cls.work / 'root/lib/fnd.1.wal'
        cls.disks = {codec: cls.build(codec) for codec in ('none', 'rle', 'lzma')}

    @classmethod
    def tearDownClass(cls):
        test_shell.ShellTests.tearDownClass.__func__(cls)

    @classmethod
    def driver(cls, source, output, codec, *options):
        command = [sys.executable, str(ROOT / 'tools/llvm-src32/driver.py'), str(source),
                   '-I', str(ROOT / 'foundation/include'), '-I', str(ROOT / 'sdk/cpt32/include'),
                   '-O1', '--compress', codec, *map(str, options), '-o', str(output)]
        if os.environ.get('CLANG'):
            command += ['--clang', os.environ['CLANG']]
        result = subprocess.run(command, capture_output=True, text=True, timeout=300)
        if result.returncode:
            raise RuntimeError(result.stdout + result.stderr)
        return output

    @classmethod
    def build(cls, codec):
        out = cls.work / f't4-{codec}'
        out.mkdir()
        exports, with_gone = out / 't4a.exports', out / 't4a.gone.exports'
        exports.write_text(EXPORTS)
        with_gone.write_text(EXPORTS + 't4_gone fn()->i32\n')
        # The program is linked against a t4a that has t4_gone, and run with
        # one that does not: a weak import the loader leaves 0.
        library = ['--wal4', '--image-id', 't4a', '--import-wal', cls.fnd]
        linked = cls.driver(HERE / 'lib.c', out / 'linked.wal', codec, *library, '--exports', with_gone,
                            '-D', 'T4_WITH_GONE')
        libs = {'t4a': cls.driver(HERE / 'lib.c', out / 't4a.wal', codec, *library, '--exports', exports)}
        imports = ['--import-wal', cls.fnd, '--import-wal', linked]
        for n in range(1, 5):
            names = out / f'd{n}.exports'
            names.write_text(f'd{n} fn()->i32\n')
            libs[f't4d{n}'] = cls.driver(HERE / 'data.c', out / f'd{n}.wal', codec, '--wal4', '--image-id',
                                         f't4d{n}', '--exports', names, '-D', f'D={n}')
            imports += ['--import-wal', libs[f't4d{n}']]
        app = cls.driver(HERE / 'app.c', out / 't4.wax', codec, '--wax4', '--image-id', 'test.wax4',
                         '--user-stack-size', '0x2000', *imports)
        cls.check_files(codec, app, libs['t4a'])
        volume = test_shell.fs2.Volume(bytearray(cls.disk))
        volume.put('/bin/t4.wax', app.read_bytes(), mode=0x3D)
        for name, path in libs.items():
            volume.put(f'/lib/{name}.1.wal', path.read_bytes(), mode=0x3D)
        return bytes(volume.img)

    @classmethod
    def check_files(cls, codec, app, library):
        for path in (app, library):
            image = wax4.read(path.read_bytes())
            used = {segment.codec for _, segment in image.segments}
            # LZMA shrinks both programs' code; RLE the library's data runs.
            if codec == 'none':
                assert used == {0}, (path, used)
            elif codec == 'lzma' or path == library:
                assert wax4.CODECS[codec] in used, (path, used)
        weak = {i.name: i.flags for i in wax4.read(app.read_bytes()).imports}
        assert weak['t4_gone'] == wax4.WEAK and weak['t4_here'] == wax4.WEAK, weak

    def run_guest(self, codec, *batches):
        run = self.work / f'run-{codec}-{self.id().split(".")[-1]}'
        run.mkdir()
        (run / 'disk.img').write_bytes(self.disks[codec])
        (run / 'config.yaml').write_text(
            'memory:\n  ram_mib: 16\n  vram_mib: 8\n'
            'disk:\n  - slot: 0\n    type: hdd\n    image: disk.img\n    read_only: false\n', encoding='utf-8')
        command = [str(self.harness), str(self.image), '42', '--frames', '660', '--dump-pcg',
                   '--cpu', os.environ.get('FOUNDATION_TEST_CPU', 'cached')]
        for i, batch in enumerate(batches):
            command += ['--type', f'{30 + i * 90}={batch}']
        result = subprocess.run(command, cwd=run, capture_output=True, text=True,
                                encoding='utf-8', errors='replace', timeout=600)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return result.stdout

    def check_run(self, codec):
        text = self.run_guest(codec, 't4; echo status=$?\\n', 't4 exit; echo status=$?\\n')
        self.assertNotIn('FAIL', text)
        self.assertEqual(text.count('failures 0\n'), 2, text)
        self.assertIn('status=0', text)
        self.assertIn('status=7', text)
        # FINI on return and on fnd_exit: the program's, then the library's.
        self.assertEqual(text.count('fini app\nfini lib\n'), 2, text)

    def test_uncompressed(self):
        self.check_run('none')

    def test_rle(self):
        self.check_run('rle')

    def test_lzma(self):
        self.check_run('lzma')

    def test_faults_run_no_finalizers(self):
        text = self.run_guest('none', 't4 text; echo text=$?\\n', 't4 data; echo data=$?\\n')
        self.assertRegex(text, r'text=-\d+')
        self.assertRegex(text, r'data=-\d+')
        self.assertNotIn('fini', text.split('PCG SCREEN BEGIN')[1])


if __name__ == '__main__':
    unittest.main()
