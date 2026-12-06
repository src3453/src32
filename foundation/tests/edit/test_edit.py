"""/bin/edit and libtcon on src32_testbench (doc/spec_Foundation_edit.md).

Builds the boot image, starts the editor from the shell, types through the
testbench's PeC and serial input, and checks the PCG text screen and the files
on the disk image.

    python -m unittest discover -s foundation/tests/edit -v

CLANG and SRC32_TESTBENCH override executable discovery.
"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(HERE.parent / 'shell'))
import test_shell  # noqa: E402
fs2 = test_shell.fs2

START = 30     # the command line; type-ahead until the shell is up
READY = 220    # the editor has drawn its first screen
STEP = 12
FRAMES = 660

SHIFT, CTRL, ALT = 225, 224, 226
KEYS = {'enter': 40, 'esc': 41, 'backspace': 42, 'tab': 43, 'home': 74, 'pgup': 75, 'delete': 76,
        'end': 77, 'pgdn': 78, 'right': 79, 'left': 80, 'down': 81, 'up': 82, ',': 54, '.': 55}


def usage(name):
    return KEYS[name] if name in KEYS else 4 + ord(name) - ord('a')


class EditTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        test_shell.ShellTests.setUpClass.__func__(cls)

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def edit(self, files, command, *steps, frames=FRAMES, step=STEP):
        """Runs the shell command, then one step every STEP frames. A step is
        text to type, ('key', name, mods...) or ('uart', bytes). Returns the
        screen rows and the disk volume after the run."""
        run = Path(tempfile.mkdtemp(dir=self.work))
        volume = fs2.Volume(bytearray(self.disk))
        for name, content in files.items():
            volume.put('/' + name, content, mode=0x24)
        (run / 'disk.img').write_bytes(bytes(volume.img))
        (run / 'config.yaml').write_text(
            'memory:\n  ram_mib: 16\n  vram_mib: 8\n'
            'disk:\n  - slot: 0\n    type: "hdd"\n    image: "disk.img"\n    read_only: false\n',
            encoding='utf-8')
        args = [str(self.harness), str(self.image), '42', '--cpu',
                os.environ.get('FOUNDATION_TEST_CPU', 'cached'), '--frames', str(frames), '--dump-pcg',
                '--type', f'{START}={command}\\n']
        for i, item in enumerate(steps):
            frame = READY + step * i
            if isinstance(item, str):
                args += ['--type', f'{frame}={item}']
            elif item[0] == 'uart':
                path = run / f'uart{i}.bin'
                path.write_bytes(item[1])
                args += ['--uart-rx', f'{frame}={path}']
            else:
                _, name, *mods = item
                down = [*mods, usage(name)]
                for code in down:
                    args += ['--key', f'{frame}:{code}:1']
                for code in reversed(down):
                    args += ['--key', f'{frame}:{code}:0']
        result = subprocess.run(args, cwd=run, capture_output=True, text=True, encoding='utf-8',
                                errors='replace', timeout=900)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        lines = result.stdout.splitlines()
        rows = lines[lines.index('PCG SCREEN BEGIN') + 1:lines.index('PCG SCREEN END')]
        return rows, fs2.Volume(bytearray((run / 'disk.img').read_bytes()))

    def read(self, volume, name):
        return volume.read(volume.resolve('/' + name))

    def ctrl(self, name):
        return ('key', name, CTRL)

    def test_screen_edit_and_save(self):
        source = b'int main(void) {\n    return 0; /* done */\n}\n'
        rows, volume = self.edit({'a.c': source}, 'edit a.c', ('key', 'down'), ('key', 'end'),
                                 '\\n// hi', self.ctrl('s'))
        self.assertEqual(rows[0], ' 1 a.c')
        self.assertEqual(rows[1:5], ['  1 int main(void) {', '  2     return 0; /* done */',
                                     '  3     // hi', '  4 }'])
        self.assertEqual(rows[5], '~')
        self.assertIn('Ln 3/4 Col 10', rows[28])
        self.assertEqual(rows[29], 'Saved a.c')
        self.assertEqual(self.read(volume, 'a.c'),
                         b'int main(void) {\n    return 0; /* done */\n    // hi\n}\n')

    def test_ctrl_c_is_a_key_and_quit_returns_to_shell(self):
        # Copy, paste and undo; then the shell has Ctrl+C back.
        rows, volume = self.edit({'t.txt': b'one\ntwo\n'}, 'edit t.txt', self.ctrl('c'), self.ctrl('v'),
                                 self.ctrl('v'), self.ctrl('z'), self.ctrl('s'), self.ctrl('q'),
                                 'echo back\\n')
        self.assertEqual(self.read(volume, 't.txt'), b'one\none\ntwo\n')
        self.assertIn('back', rows)
        self.assertNotIn('^C', rows)

    def test_selection_cut_undo_redo_and_discard(self):
        rows, volume = self.edit({'t.txt': b'abcdef\n'}, 'edit t.txt',
                                 ('key', 'right', SHIFT), ('key', 'right', SHIFT), self.ctrl('x'),
                                 ('key', 'end'), self.ctrl('v'), self.ctrl('z'), self.ctrl('y'))
        self.assertEqual(rows[1], '  1 cdefab')
        self.assertEqual(rows[0], ' 1 t.txt*')
        self.assertEqual(self.read(volume, 't.txt'), b'abcdef\n')
        rows, volume = self.edit({'t.txt': b'abc\n'}, 'edit t.txt', 'x', self.ctrl('q'), 'n')
        self.assertEqual(self.read(volume, 't.txt'), b'abc\n')

    def test_search_replace_and_goto(self):
        text = b''.join(b'line %d foo\n' % i for i in range(1, 101))
        rows, volume = self.edit({'t.txt': text}, 'edit t.txt', self.ctrl('r'), 'foo\\n', 'barbaz\\n', 'a',
                                 self.ctrl('s'), self.ctrl('l'), '60\\n', step=24)
        self.assertEqual(self.read(volume, 't.txt'), text.replace(b'foo', b'barbaz'))
        self.assertIn(' 60 line 60 barbaz', rows)
        self.assertIn('Ln 60/100 Col 1', rows[28])

    def test_scrolling_matches_a_full_redraw(self):
        # Moves that use CSI L / M must leave what a redraw (Ctrl+W) leaves.
        text = b''.join(b'row %03d %s\n' % (i, b'abc' * (i % 5)) for i in range(1, 121))
        moves = [('key', 'pgdn'), ('key', 'pgdn'), ('key', 'up'), ('key', 'pgup'), '\\n', '\\n',
                 self.ctrl('k'), ('key', 'down'), self.ctrl('d'), ('key', 'up', ALT)]
        moves += [('key', 'down')] * 12
        scrolled, _ = self.edit({'t.txt': text}, 'edit t.txt', *moves)
        redrawn, _ = self.edit({'t.txt': text}, 'edit t.txt', *moves, self.ctrl('w'))
        self.assertEqual(scrolled, redrawn)
        self.assertTrue(scrolled[27].strip().split()[0].isdigit(), scrolled)

    def test_tabs_new_files_and_crlf(self):
        rows, volume = self.edit({'a.txt': b'A\r\nB\r\n'}, 'edit a.txt new.sh', 'x', self.ctrl('s'),
                                 ('key', '.', ALT), '# note', self.ctrl('s'))
        self.assertEqual(rows[0], ' 1 a.txt   2 new.sh')
        self.assertEqual(rows[1], '  1 # note')
        self.assertEqual(self.read(volume, 'a.txt'), b'xA\r\nB\r\n')
        self.assertEqual(self.read(volume, 'new.sh'), b'# note\n')

    def test_shortening_loaded_lines_and_line_endings(self):
        # Lines still pointing into the loaded file are shortened first: the copy must hold
        # all of the old line. A lone newline, an empty file and no final newline keep their form.
        long = b'0123456789' * 20
        rows, volume = self.edit({'a': long + b'\n' + long + b'\n', 'n': b'\n', 'e': b'', 'x': b'end'},
                                 'edit a n e x', ('key', 'delete'), ('key', 'down'), ('key', 'end'),
                                 ('key', 'backspace'), ('key', 'home'), '\\n', self.ctrl('s'),
                                 ('key', '.', ALT), self.ctrl('s'), ('key', '.', ALT), 'q', self.ctrl('s'),
                                 ('key', '.', ALT), self.ctrl('s'))
        self.assertEqual(self.read(volume, 'a'), long[1:] + b'\n\n' + long[:-1] + b'\n')
        self.assertEqual(self.read(volume, 'n'), b'\n')
        self.assertEqual(self.read(volume, 'e'), b'q\n')
        self.assertEqual(self.read(volume, 'x'), b'end')

    def test_japanese_from_the_serial_line(self):
        original = '日本語テキスト\nabc\n'.encode()
        rows, volume = self.edit({'j.txt': original}, 'mode 8x16; edit j.txt', ('key', 'right'),
                                 ('uart', 'かな'.encode()), ('key', 'delete'), ('key', 'down'),
                                 ('uart', b'\x1b[1;5C!'), self.ctrl('s'), step=30)
        self.assertEqual(self.read(volume, 'j.txt').decode(), '日かな語テキスト\nabc!\n')
        self.assertIn('Ln 2/2 Col 5', rows[28])


if __name__ == '__main__':
    unittest.main()
