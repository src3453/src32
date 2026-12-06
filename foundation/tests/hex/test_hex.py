"""/bin/hex on libtcon and src32_testbench (doc/spec_Foundation_shell.md section 10.3).

Starts the editor from the shell with the edit test harness, types through the
testbench's PeC input, and checks the PCG text screen and the files on the disk image.

    python -m unittest discover -s foundation/tests/hex -v

CLANG and SRC32_TESTBENCH override executable discovery.
"""
from pathlib import Path
import sys
import unittest

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / 'edit'))
import test_edit  # noqa: E402

CTRL = test_edit.CTRL


class HexTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        test_edit.EditTests.setUpClass.__func__(cls)

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    edit = test_edit.EditTests.edit
    read = test_edit.EditTests.read

    def ctrl(self, name):
        return ('key', name, CTRL)

    def test_nibbles_ascii_delete_and_save(self):
        rows, volume = self.edit({'h.bin': b'0123456789ABCD'}, 'hex h.bin',
                                 '58', '\\t', 'Z', ('key', 'delete'), '\\t', '41', self.ctrl('s'), step=20)
        # '58' sets byte 0 in two nibbles, the ASCII pane sets the next, Delete zeroes one.
        self.assertEqual(self.read(volume, 'h.bin'), b'XZ\x00A456789ABCD')
        self.assertTrue(rows[0].startswith(' HEX h.bin'), rows[0])
        self.assertTrue(rows[1].startswith('SIZE 14'), rows[1])
        self.assertTrue(rows[3].startswith('0000 58 5A 00 41 34'), rows[3])

    def test_edit_beyond_64k_writes_only_the_changed_bytes(self):
        data = bytes((i * 7 + i // 251) & 0xFF for i in range(200000))
        rows, volume = self.edit({'big.bin': data}, 'hex big.bin',
                                 self.ctrl('l'), '2ABCF\\n', 'ff', self.ctrl('s'), step=30)
        expected = bytearray(data)
        expected[0x2ABCF] = 0xFF
        self.assertEqual(self.read(volume, 'big.bin'), bytes(expected))
        self.assertTrue(any(r.startswith('02ABC0') or r.startswith('0002ABC0') for r in rows), rows)

    def test_undo_redo_and_discard(self):
        rows, volume = self.edit({'h.bin': bytes(8)}, 'hex h.bin',
                                 'ab', 'cd', self.ctrl('z'), self.ctrl('z'), self.ctrl('y'),
                                 self.ctrl('q'), 'n', self.ctrl('q'), 'y', 'echo back\\n', step=20)
        self.assertEqual(self.read(volume, 'h.bin'), bytes(8))
        self.assertIn('back', rows)
        self.assertIn('UNSAVED CHANGES DISCARDED', ' '.join(rows))

    def test_find_hex_and_text(self):
        data = bytes(100) + b'hello' + bytes(50) + b'\xde\xad\xbe\xef' + bytes(20)
        rows, volume = self.edit({'f.bin': data}, 'hex f.bin',
                                 self.ctrl('f'), 'de ad be\\n', 'ff', self.ctrl('s'), step=24)
        expected = bytearray(data)
        expected[155] = 0xFF
        self.assertEqual(self.read(volume, 'f.bin'), bytes(expected))
        rows, volume = self.edit({'f.bin': data}, 'hex f.bin',
                                 '\\t', self.ctrl('f'), 'hello\\n', 'J', self.ctrl('s'), step=24)
        expected = bytearray(data)
        expected[100] = ord('J')
        self.assertEqual(self.read(volume, 'f.bin'), bytes(expected))

    def test_errors_and_ctrl_c_is_a_key(self):
        rows, _ = self.edit({'e.bin': b''}, 'hex e.bin', 'echo $?\\n', step=20)
        self.assertTrue(any('empty file has nothing to edit' in r for r in rows), rows)
        rows, _ = self.edit({}, 'hex nope', 'hex\\n', step=20)
        self.assertIn('hex: nope: not found (-10)', rows)
        self.assertIn('usage: hex path', rows)
        rows, volume = self.edit({'k.bin': b'abc'}, 'hex k.bin', self.ctrl('c'), '41', self.ctrl('s'),
                                 self.ctrl('q'), 'echo back\\n', step=20)
        self.assertEqual(self.read(volume, 'k.bin'), b'Abc')
        self.assertIn('back', rows)


if __name__ == '__main__':
    unittest.main()
