"""PikaPython on Foundation: script execution and REPL (doc/spec_Foundation_pikapython.md).

Builds the default shell image (which now carries /lib/pika.1.wal and
/bin/pika.wax), writes a script into a copy of the FS2 disk, and drives the
shell through src32_testbench. The kernel's stop tick makes the run end with
R1=42; both the file run and the interactive REPL must reach the shell prompt.
"""
import subprocess
import sys
from pathlib import Path
import unittest

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(ROOT / 'foundation/tests/shell'))
import test_shell  # noqa: E402

# These run the bytecode embedded in the interpreter (#210): subscripts, len,
# for over a container, `in`, max/min, join and dict.update. Two scripts,
# because builtin calls are slow (#211) and the kernel stops after 10 seconds.
CONTAINERS = b"""t = [3, 4]
t[0] = 9
print('A', t[0], t[1], len(t))
s = 0
for x in t:
    s = s + x
print('B', s)
d = {'a': 1}
d['b'] = 2
print('C', d['a'], d['b'], len(d))
u = (5, 6)
print('D', u[1], len(u))
if 4 in t:
    if not 7 in t:
        print('E in')
"""
METHODS = b"""print('F', max(1, 5, 3), min(4, 2, 8))
d = {'a': 1}
d.update({'c': 3})
print('G', d['c'])
print('H', ','.join(['x', 'y']))
"""


class PikaTests(test_shell.ShellTests):
    @classmethod
    def setUpClass(cls):
        super().setUpClass()
        # Under /usr: the inherited shell tests expect the image's own root listing.
        vol = test_shell.fs2.Volume(bytearray(cls.disk))
        vol.put('/usr/pika_test.py',
                b'print(42)\n'
                b'print([1, 2, 3])\n'
                b'print({"a": 1})\n',
                mode=0x24)
        vol.put('/usr/pika_cont.py', CONTAINERS, mode=0x24)
        vol.put('/usr/pika_meth.py', METHODS, mode=0x24)
        cls.disk = bytes(vol.img)

    def test_script_and_repl(self):
        rows = self.screen(
            'pika /usr/pika_test.py\\n', 'pika\\n', 'print(9)\\n', 'exit()\\n',
            at_frames=[30, 250, 400, 500])
        text = '\n'.join(rows)
        self.assertIn('pikapython.com', text)
        self.assertIn('\n42\n', '\n' + text + '\n')
        self.assertIn('[1, 2, 3]', text)
        self.assertIn("{'a': 1}", text)
        self.assertIn('\n9\n', '\n' + text + '\n')
        self.assertNotIn('fault', text)

    def check_script(self, path, lines):
        rows = self.screen(f'pika {path}\\n')
        for line in lines:
            self.assertIn(line, rows)
        self.assertNotIn('fault', chr(10).join(rows))

    def test_containers(self):
        self.check_script('/usr/pika_cont.py', ('A 9 4 2', 'B 13', 'C 1 2 2', 'D 6 2', 'E in'))

    def test_container_methods(self):
        self.check_script('/usr/pika_meth.py', ('F 5 2', 'G 3', 'H x,y'))

    def test_embedded_bytecode_byte_order(self):
        tool = ROOT / 'foundation/lib/pika/bytecode_endian.py'
        result = subprocess.run([sys.executable, str(tool), '--check'], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == '__main__':
    unittest.main()
