"""PikaPython on Foundation: script execution and REPL (doc/spec_Foundation_pikapython.md).

Builds the default shell image (which now carries /lib/pika.1.wal and
/bin/pika.wax), writes a script into a copy of the FS2 disk, and drives the
shell through src32_testbench. The kernel's stop tick makes the run end with
R1=42; both the file run and the interactive REPL must reach the shell prompt.
"""
import sys
from pathlib import Path
import unittest

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(ROOT / 'foundation/tests/shell'))
import test_shell  # noqa: E402


class PikaTests(test_shell.ShellTests):
    @classmethod
    def setUpClass(cls):
        super().setUpClass()
        vol = test_shell.fs2.Volume(bytearray(cls.disk))
        vol.put('/pika_test.py',
                b'print(42)\n'
                b'print([1, 2, 3])\n'
                b'print({"a": 1})\n',
                mode=0x24)
        cls.disk = bytes(vol.img)

    def test_script_and_repl(self):
        rows = self.screen(
            'pika /pika_test.py\\n', 'pika\\n', 'print(9)\\n', 'exit()\\n',
            at_frames=[30, 250, 400, 500])
        text = '\n'.join(rows)
        self.assertIn('pikapython.com', text)
        self.assertIn('\n42\n', '\n' + text + '\n')
        self.assertIn('[1, 2, 3]', text)
        self.assertIn("{'a': 1}", text)
        self.assertIn('\n9\n', '\n' + text + '\n')
        self.assertNotIn('fault', text)


if __name__ == '__main__':
    unittest.main()
