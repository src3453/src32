"""The desktop shell (/bin/desktop with the applications calc and about) on the display server.

Run python -m unittest discover -s foundation/tests/desktop -v, also FND_MM=nommu.
Needs src32_testbench and Clang (see tests/shell). The mouse is driven by the host: pos X:Y, button N:0|1.
"""
import os
from pathlib import Path
import subprocess
import sys
import unittest

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / 'shell'))
sys.path.insert(0, str(HERE.parent / 'guisrv'))
import test_shell
from testfont import make_test_ttf  # noqa: E402

DESKTOP, FACE, WHITE, SHADOW, TITLE = 0x006060, 0xC0C0C0, 0xFFFFFF, 0x808080, 0x0000A8


FONT = (HERE.parents[2] / 'assets/unifont-bmp.chr').read_bytes()
KEYS = {'e': 0x08, 'c': 0x06, 'h': 0x0B, 'o': 0x12, 'x': 0x1B, ' ': 0x2C, '\n': 0x28, 'l': 0x0F, 's': 0x16}


def glyph_points(ch, x, y, on, off):
    """One lit and one unlit pixel of the 8x16 glyph drawn with its top left at (x, y)."""
    slot = FONT[ord(ch) * 32:(ord(ch) + 1) * 32]
    rows = [slot[r * 2] for r in range(16)]
    lit = next((r, c) for r in range(16) for c in range(8) if rows[r] & (0x80 >> c))
    dark = next((r, c) for r in range(16) for c in range(8) if not rows[r] & (0x80 >> c))
    return [(x + lit[1], y + lit[0], on), (x + dark[1], y + dark[0], off)]


def typing(text, start, step=3):
    specs = []
    for i, ch in enumerate(text):
        f = start + i * step
        specs += [f'{f}:{KEYS[ch]}:1', f'{f + 1}:{KEYS[ch]}:0']
    return specs


class DesktopTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        test_shell.ShellTests.setUpClass.__func__(cls)

    @classmethod
    def tearDownClass(cls):
        test_shell.ShellTests.tearDownClass.__func__(cls)

    def run_desktop(self, mouse, pixels, frames=520, keys=(), fonts=False):
        run = self.work / self.id().split('.')[-1]
        run.mkdir()
        disk = self.disk
        if fonts:  # the display server finds a TrueType font in /etc/gui.conf
            volume = test_shell.fs2.Volume(bytearray(disk))
            volume.mkdir('/etc', parents=True)
            volume.mkdir('/fonts', parents=True)
            volume.put('/fonts/test.ttf', make_test_ttf())
            volume.put('/etc/gui.conf', b'atlas 64\nfont 1 /fonts/test.ttf 16\n')
            disk = bytes(volume.img)
        (run / 'disk.img').write_bytes(disk)
        (run / 'config.yaml').write_text(
            'memory:\n  ram_mib: 16\n  vram_mib: 8\n'
            'disk:\n  - slot: 0\n    type: hdd\n    image: disk.img\n    read_only: false\n', encoding='utf-8')
        command = [str(self.harness), str(self.image), '42', '--frames', str(frames), '--dump-pcg',
                   '--cpu', os.environ.get('FOUNDATION_TEST_CPU', 'cached'), '--allow-running',
                   '--type', '30=desktop\\n']
        for spec in mouse: command += ['--mouse', spec]
        for spec in keys: command += ['--key', spec]
        if os.environ.get('DESKTOP_DUMP'): command += ['--dump-framebuffer', os.environ['DESKTOP_DUMP']]
        for x, y, rgb in ([] if os.environ.get('DESKTOP_DUMP') else pixels): command += ['--expect-pixel', f'{x}:{y}={rgb:#x}']
        result = subprocess.run(command, cwd=run, capture_output=True, text=True,
                                encoding='utf-8', errors='replace', timeout=600)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    # The desktop window is 640x452, the taskbar 640x28 at y 452. The Calculator opens with its client
    # area at (200,120), 184x148 (title bar y 102..119).
    # With a TrueType font in /etc/gui.conf the panels use it (see tests/guisrv/testfont.py: 'A' is a 12.8 px square).
    # The About icon is the fourth button (16, 112), 120x24 with its text at (24, 116): the square is solid at
    # (35, 121), where the Unifont's 'A' (7 pixels wide) leaves the white button face.
    def test_truetype_font_in_the_desktop(self):
        self.run_desktop([], [(35, 121, 0), (130, 120, WHITE), (140, 120, DESKTOP), (600, 100, DESKTOP),
                              (300, 470, FACE)], fonts=True)

    def test_background_taskbar_and_icons(self):
        self.run_desktop([], [(600, 100, DESKTOP), (300, 470, FACE), (30, 460, WHITE),  # Start button
                              (20, 20, WHITE), (16, 30, SHADOW)])                       # the Terminal icon

    def test_icon_starts_an_application(self):
        self.run_desktop(['250:pos:60:90', '255:button:0:1', '260:button:0:0'],
                         [(300, 110, TITLE), (380, 260, FACE),   # the Calculator window
                          (80, 460, WHITE)], frames=420)         # its taskbar button ("[Calculator]" is focused)

    def test_closing_the_application_updates_the_taskbar(self):
        self.run_desktop(['250:pos:60:90', '255:button:0:1', '260:button:0:0',
                          '330:pos:375:110', '335:button:0:1', '340:button:0:0'],
                         [(300, 110, DESKTOP), (80, 460, FACE)], frames=480)

    def test_start_menu_launches(self):
        self.run_desktop(['200:pos:30:466', '205:button:0:1', '210:button:0:0'],
                         [(4, 376, WHITE), (130, 378, FACE), (300, 300, DESKTOP)], frames=260)

    def test_start_menu_item_opens_an_application(self):
        self.run_desktop(['200:pos:30:466', '205:button:0:1', '210:button:0:0',
                          '250:pos:60:386', '255:button:0:1', '260:button:0:0'],
                         [(300, 110, TITLE), (130, 378, DESKTOP)], frames=420)  # the menu closed again

    # The Terminal's client area is at (60,40); its text rows are 16 px apart from y = 2 within it, the
    # columns 8 px apart from x = 4. Row 1 holds the prompt "/> " and the typed line, row 2 the output.
    def test_terminal_runs_a_program(self):
        pixels = (glyph_points('e', 60 + 4 + 24, 40 + 2 + 16, 0xFFFFFF, 0)      # "/> e": the echoed command
                  + glyph_points('x', 60 + 4, 40 + 2 + 32, 0xFFFFFF, 0))          # the program's output
        self.run_desktop(['250:pos:60:28', '255:button:0:1', '260:button:0:0'], pixels, frames=700,
                         keys=typing('echo x\n', 420))

    # The Files window's client area is at (120,90): the path label at (128,96), then one 24 px button per
    # entry from y = 114 (directories first, so "bin/" is the first button of the root).
    def test_files_lists_a_directory_and_enters_it(self):
        pixels = (glyph_points('b', 136, 96, 0, FACE) +                          # the label became "/bin"
                  [(129, 150, WHITE), (128, 150, SHADOW)])                       # the first button, "about.wax"
        self.run_desktop(['250:pos:60:54', '255:button:0:1', '260:button:0:0',
                          '330:pos:200:126', '335:button:0:1', '340:button:0:0'], pixels, frames=450)


if __name__ == '__main__':
    unittest.main()
