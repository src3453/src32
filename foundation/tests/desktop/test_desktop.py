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
import test_shell

DESKTOP, FACE, WHITE, SHADOW, TITLE = 0x006060, 0xC0C0C0, 0xFFFFFF, 0x808080, 0x0000A8


class DesktopTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        test_shell.ShellTests.setUpClass.__func__(cls)

    @classmethod
    def tearDownClass(cls):
        test_shell.ShellTests.tearDownClass.__func__(cls)

    def run_desktop(self, mouse, pixels, frames=520):
        run = self.work / self.id().split('.')[-1]
        run.mkdir()
        (run / 'disk.img').write_bytes(self.disk)
        (run / 'config.yaml').write_text(
            'memory:\n  ram_mib: 16\n  vram_mib: 4\n'
            'disk:\n  - slot: 0\n    type: hdd\n    image: disk.img\n    read_only: false\n', encoding='utf-8')
        command = [str(self.harness), str(self.image), '42', '--frames', str(frames), '--dump-pcg',
                   '--cpu', os.environ.get('FOUNDATION_TEST_CPU', 'cached'), '--allow-running',
                   '--type', '30=desktop\\n']
        for spec in mouse: command += ['--mouse', spec]
        for x, y, rgb in pixels: command += ['--expect-pixel', f'{x}:{y}={rgb:#x}']
        result = subprocess.run(command, cwd=run, capture_output=True, text=True,
                                encoding='utf-8', errors='replace', timeout=600)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    # The desktop window is 640x452, the taskbar 640x28 at y 452. The Calculator opens with its client
    # area at (200,120), 184x148 (title bar y 102..119).
    def test_background_taskbar_and_icons(self):
        self.run_desktop([], [(600, 100, DESKTOP), (300, 470, FACE), (30, 460, WHITE),  # Start button
                              (20, 20, WHITE), (16, 30, SHADOW)])                       # the Calculator icon

    def test_icon_starts_an_application(self):
        self.run_desktop(['250:pos:60:28', '255:button:0:1', '260:button:0:0'],
                         [(300, 110, TITLE), (380, 260, FACE),   # the Calculator window
                          (80, 460, WHITE)], frames=420)         # its taskbar button ("[Calculator]" is focused)

    def test_closing_the_application_updates_the_taskbar(self):
        self.run_desktop(['250:pos:60:28', '255:button:0:1', '260:button:0:0',
                          '330:pos:375:110', '335:button:0:1', '340:button:0:0'],
                         [(300, 110, DESKTOP), (80, 460, FACE)], frames=480)

    def test_start_menu_launches(self):
        self.run_desktop(['200:pos:30:466', '205:button:0:1', '210:button:0:0'],
                         [(4, 376, WHITE), (130, 378, FACE), (300, 300, DESKTOP)], frames=260)

    def test_start_menu_item_opens_an_application(self):
        self.run_desktop(['200:pos:30:466', '205:button:0:1', '210:button:0:0',
                          '250:pos:60:386', '255:button:0:1', '260:button:0:0'],
                         [(300, 110, TITLE), (130, 378, DESKTOP)], frames=420)  # the menu closed again


if __name__ == '__main__':
    unittest.main()
