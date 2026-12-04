"""/dev/input, FB_WAIT_VSYNC and the console's raw feed (doc/spec_CGE.md 12.1, 12.2).

Run python -m unittest discover -s foundation/tests/input -v, also with FND_MM=nommu.
The guest (guest.c) runs in the real shell; the testbench injects events with --key,
--pad and --mouse at fixed frames.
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


class InputTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        test_shell.ShellTests.setUpClass.__func__(cls)
        guest = cls.work / 'inputcheck.wax'
        command = [sys.executable, str(ROOT / 'tools/llvm-src32/driver.py'), str(HERE / 'guest.c'),
                   '-I', str(ROOT / 'foundation/include'), '-I', str(ROOT / 'sdk/cpt32/include'),
                   '-O1', '--wax3', '--page-align', '--image-id', 'test.input',
                   '--import-wal', str(cls.work / 'root/lib/fnd.1.wal'),
                   '--origin', '0x800000', '--stack-top', '0xC00000', '-o', str(guest)]
        if os.environ.get('CLANG'):
            command += ['--clang', os.environ['CLANG']]
        subprocess.run(command, check=True, capture_output=True, text=True, timeout=120)
        volume = test_shell.fs2.Volume(bytearray(cls.disk))
        volume.put('/bin/inputcheck.wax', guest.read_bytes(), mode=0x3D)
        cls.disk = bytes(volume.img)

    @classmethod
    def tearDownClass(cls):
        test_shell.ShellTests.tearDownClass.__func__(cls)

    def run_guest(self, batches, injected, frames=900, cpu='cached'):
        run = self.work / self.id().split('.')[-1]
        run.mkdir()
        (run / 'disk.img').write_bytes(self.disk)
        (run / 'config.yaml').write_text(
            'memory:\n  ram_mib: 16\n  vram_mib: 4\n'
            'disk:\n  - slot: 0\n    type: hdd\n    image: disk.img\n    read_only: false\n', encoding='utf-8')
        command = [str(self.harness), str(self.image), '42', '--frames', str(frames), '--dump-pcg',
                   '--cpu', os.environ.get('FOUNDATION_TEST_CPU', cpu)]
        for frame, text in batches:
            command += ['--type', f'{frame}={text}']
        for option, spec in injected:
            command += [option, spec]
        result = subprocess.run(command, cwd=run, capture_output=True, text=True,
                                encoding='utf-8', errors='replace', timeout=900)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return result.stdout

    def test_state_events_grab_and_vsync(self):
        # The guest starts around frame 40; events arrive while it polls. A grabbed 'x' that leaked
        # to the console would be read by the shell after the guest exits and turn the next
        # command into 'xecho ...' (not found, status != 0).
        injected = [
            ('--key', '200:4:1'), ('--key', '210:4:0'),
            ('--key', '212:27:1'), ('--key', '213:27:0'),       # 'x' while grabbed
            ('--pad', '203:0:connect'), ('--pad', '205:0:button:0:1'), ('--pad', '215:0:button:0:0'),
            ('--pad', '206:0:axis:0:-1234'),
            ('--mouse', '207:rel:5:-3'), ('--mouse', '208:button:0:1'), ('--mouse', '209:wheel:120:0'),
        ]
        text = self.run_guest([(40, 'inputcheck\\n'), (120, 'echo early=$?\\n'), (600,'echo status=$?\\n')], injected)
        self.assertIn('input passed', text)
        self.assertIn('status=0', text)


if __name__ == '__main__':
    unittest.main()
