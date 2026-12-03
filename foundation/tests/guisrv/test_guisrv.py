"""The display server "gui" (services/gui): windows, composition, the cursor, dragging and events.

Run python -m unittest discover -s foundation/tests/guisrv -v, also FND_MM=nommu.
Needs src32_testbench and Clang (see tests/shell).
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

DESKTOP, FACE, WHITE, SHADOW, TITLE, TITLE_OFF = 0x006060, 0xC0C0C0, 0xFFFFFF, 0x808080, 0x0000A8, 0x707080


class GuiServerTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        test_shell.ShellTests.setUpClass.__func__(cls)
        guest = cls.work / 'guischeck.wax'
        command = [sys.executable, str(ROOT / 'tools/llvm-src32/driver.py'), str(HERE / 'guest.c'),
                   '-I', str(ROOT / 'foundation/include'), '-I', str(ROOT / 'sdk/cpt32/include'),
                   '-O1', '--wax3', '--page-align', '--image-id', 'test.guisrv',
                   '--import-wal', str(cls.work / 'root/lib/fnd.1.wal'),
                   '--import-wal', str(cls.work / 'root/lib/gui.1.wal'),
                   '--origin', '0xA00000', '--stack-top', '0xE00000', '-o', str(guest)]
        if os.environ.get('CLANG'):
            command += ['--clang', os.environ['CLANG']]
        subprocess.run(command, check=True, capture_output=True, text=True, timeout=120)
        volume = test_shell.fs2.Volume(bytearray(cls.disk))
        volume.put('/bin/guischeck.wax', guest.read_bytes(), mode=0x3D)
        cls.disk = bytes(volume.img)

    @classmethod
    def tearDownClass(cls):
        test_shell.ShellTests.tearDownClass.__func__(cls)

    def run_guest(self, *batches, cpu='cached', pixels=(), mouse=(), keys=(), frames=420, running=False):
        run = self.work / self.id().split('.')[-1]
        run.mkdir()
        (run / 'disk.img').write_bytes(self.disk)
        (run / 'config.yaml').write_text(
            'memory:\n  ram_mib: 16\n  vram_mib: 4\n'
            'disk:\n  - slot: 0\n    type: hdd\n    image: disk.img\n    read_only: false\n', encoding='utf-8')
        command = [str(self.harness), str(self.image), '42', '--frames', str(frames), '--dump-pcg',
                   '--cpu', os.environ.get('FOUNDATION_TEST_CPU', cpu)]
        for i, batch in enumerate(batches):
            command += ['--type', f'{30 + i * 40}={batch}']
        if running: command += ['--allow-running']
        for spec in mouse: command += ['--mouse', spec]
        for spec in keys: command += ['--key', spec]
        for x, y, rgb in pixels: command += ['--expect-pixel', f'{x}:{y}={rgb:#x}']
        result = subprocess.run(command, cwd=run, capture_output=True, text=True,
                                encoding='utf-8', errors='replace', timeout=600)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return result.stdout

    # Window one: client area (100,100) 200x120, title bar y 82..99. Window two: (180,140) 200x120,
    # title bar y 122..139, above window one and focused. The cursor is at (320, 240) after the mouse event.
    def test_windows_overlap_and_the_cursor_is_drawn(self):
        self.run_guest('guischeck v\\n', frames=400, running=True,
                       mouse=['150:pos:320:240'], pixels=[
            (10, 10, DESKTOP), (639, 479, DESKTOP),
            (250, 90, TITLE_OFF), (300, 130, TITLE),   # inactive and active title bars
            (110, 210, FACE),                          # window one, not covered
            (250, 200, WHITE),                         # window two covers window one here
            (99, 110, 0),                             # the 1 pixel black border around window one
            (110, 110, SHADOW),                        # the button's outline
            (320, 240, 0), (321, 242, WHITE)])         # the cursor: black outline, white inside

    def test_dragging_the_title_bar_moves_the_window(self):
        self.run_guest('guischeck d\\n', frames=420, running=True,
                       mouse=['150:pos:300:130', '155:button:0:1', '160:pos:320:140', '165:pos:340:160',
                              '170:button:0:0'], pixels=[
            (400, 160, TITLE),                         # window two's title bar, moved by (40, 30)
            (290, 130, FACE),                          # where its title bar was: window one shows again
            (190, 240, DESKTOP),                       # and the desktop where its lower left part was
            (250, 200, WHITE)])

    def test_dragging_shows_only_an_outline_until_the_button_is_released(self):
        # Held at (340,160): the window has not moved; a 2 px dotted frame (black where x+y is even) is
        # drawn around where it would go (outer rectangle from (219,151)).
        self.run_guest('guischeck d\\n', frames=420, running=True,
                       mouse=['150:pos:300:130', '155:button:0:1', '160:pos:320:140', '165:pos:340:160'], pixels=[
            (300, 130, TITLE),                         # the title bar has not moved
            (190, 240, WHITE),                         # nor has the window's body
            (300, 151, WHITE), (300, 152, 0),          # the outline's top edge, a dotted pattern
            (301, 151, 0), (301, 152, WHITE),
            (300, 170, WHITE)])                        # the body shows through inside the frame

    def test_events_reach_the_client_and_the_session_ends(self):
        text = self.run_guest('guischeck e\\n', 'echo status=$?\\n', frames=660,
                              mouse=['150:pos:250:200', '155:button:0:1', '160:button:0:0',
                                     '175:pos:370:130', '180:button:0:1', '185:button:0:0'],
                              keys=['165:4:1', '170:4:0'])
        self.assertIn('guisrv passed', text)
        self.assertIn('status=0', text)


if __name__ == '__main__':
    unittest.main()
