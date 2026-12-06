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

sys.path.insert(0, str(HERE.parent / 'desktop'))
from test_desktop import glyph_points  # noqa: E402

DESKTOP, FACE, WHITE, SHADOW, TITLE, TITLE_OFF = 0x006060, 0xC0C0C0, 0xFFFFFF, 0x808080, 0x0000A8, 0x707080


def make_test_ttf():
    """A TrueType font with three glyphs, 1000 units per em, ascent 800 and descent 200 (a 16 px font has a
    scale of 0.016): .notdef (empty), U+0041 'A' = the square (0,0)-(800,800), advance 900, and U+00E9 = the
    rectangle (100,0)-(500,400), advance 700. Solid rectangles make every pixel's coverage known."""
    import struct

    def glyph(x0, y0, x1, y1):
        pts = [(x0, y0), (x0, y1), (x1, y1), (x1, y0)]  # clockwise
        out = struct.pack('>hhhhh', 1, x0, y0, x1, y1) + struct.pack('>HH', 3, 0) + bytes([1] * 4)
        px = py = 0
        for x, y in pts:
            out += struct.pack('>h', x - px); px = x
        for x, y in pts:
            out += struct.pack('>h', y - py); py = y
        return out + bytes(len(out) % 2)

    glyphs = [b'', glyph(0, 0, 800, 800), glyph(100, 0, 500, 400)]
    advances = [500, 900, 700]
    loca, glyf = [], b''
    for g in glyphs:
        loca.append(len(glyf) // 2)
        glyf += g
    loca.append(len(glyf) // 2)
    head = struct.pack('>IIIIHHqqhhhhHHhhh', 0x00010000, 0, 0, 0x5F0F3CF5, 0, 1000, 0, 0, 0, 0, 900, 800, 0, 8, 2, 0, 0)
    hhea = struct.pack('>IhhhHhhhhhhhhhhhH', 0x00010000, 800, -200, 0, 900, 0, 0, 900, 1, 0, 0, 0, 0, 0, 0, 0, 3)
    maxp = struct.pack('>IH', 0x00005000, 3)
    hmtx = b''.join(struct.pack('>Hh', a, 0) for a in advances)
    segs = [(0x41, 0x41, 1), (0xE9, 0xE9, 2), (0xFFFF, 0xFFFF, 0)]
    n = len(segs)
    sub = struct.pack('>HHHHHHH', 4, 16 + 8 * n, 0, 2 * n, 2 * 2, 1, 2 * n - 4)
    sub += b''.join(struct.pack('>H', e) for _, e, _ in segs) + struct.pack('>H', 0)
    sub += b''.join(struct.pack('>H', st) for st, _, _ in segs)
    sub += b''.join(struct.pack('>H', ((g - st) & 0xFFFF) if st != 0xFFFF else 1) for st, _, g in segs)
    sub += bytes(2 * n)
    cmap = struct.pack('>HHHHI', 0, 1, 3, 1, 12) + sub
    tables = {b'cmap': cmap, b'glyf': glyf, b'head': head, b'hhea': hhea, b'hmtx': hmtx,
              b'loca': b''.join(struct.pack('>H', v) for v in loca), b'maxp': maxp}
    out = struct.pack('>IHHHH', 0x00010000, len(tables), 64, 2, 16)
    offset = 12 + 16 * len(tables)
    body = b''
    for tag in sorted(tables):
        data = tables[tag]
        out += tag + struct.pack('>III', 0, offset + len(body), len(data))
        body += data + bytes(-len(data) % 4)
    return out + body


class GuiServerTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        test_shell.ShellTests.setUpClass.__func__(cls)
        guest = cls.work / 'guischeck.wax'
        command = [sys.executable, str(ROOT / 'tools/llvm-src32/driver.py'), str(HERE / 'guest.c'),
                   '-I', str(ROOT / 'foundation/include'), '-I', str(ROOT / 'sdk/cpt32/include'),
                   '-O1', '--wax4', '--image-id', 'test.guisrv',
                   '--import-wal', str(cls.work / 'root/lib/fnd.1.wal'),
                   '--import-wal', str(cls.work / 'root/lib/gui.1.wal'),
                   '-o', str(guest)]
        if os.environ.get('CLANG'):
            command += ['--clang', os.environ['CLANG']]
        subprocess.run(command, check=True, capture_output=True, text=True, timeout=120)
        volume = test_shell.fs2.Volume(bytearray(cls.disk))
        volume.put('/bin/guischeck.wax', guest.read_bytes(), mode=0x3D)
        volume.mkdir('/etc', parents=True)
        volume.mkdir('/fonts', parents=True)
        volume.put('/fonts/test.ttf', make_test_ttf())
        volume.put('/etc/gui.conf', b'# test\natlas 64\nfont 1 /fonts/test.ttf 16\n')
        cls.disk = bytes(volume.img)

    @classmethod
    def tearDownClass(cls):
        test_shell.ShellTests.tearDownClass.__func__(cls)

    def run_guest(self, *batches, cpu='cached', pixels=(), mouse=(), keys=(), frames=420, running=False):
        run = self.work / self.id().split('.')[-1]
        run.mkdir()
        (run / 'disk.img').write_bytes(self.disk)
        (run / 'config.yaml').write_text(
            'memory:\n  ram_mib: 16\n  vram_mib: 8\n'
            'disk:\n  - slot: 0\n    type: hdd\n    image: disk.img\n    read_only: false\n', encoding='utf-8')
        command = [str(self.harness), str(self.image), '42', '--frames', str(frames), '--dump-pcg',
                   '--cpu', os.environ.get('FOUNDATION_TEST_CPU', cpu)]
        for i, batch in enumerate(batches):
            command += ['--type', f'{30 + i * 40}={batch}']
        if running: command += ['--allow-running']
        for spec in mouse: command += ['--mouse', spec]
        for spec in keys: command += ['--key', spec]
        if os.environ.get('GUISRV_DUMP'): command += ['--dump-framebuffer', os.environ['GUISRV_DUMP']]
        for x, y, rgb in ([] if os.environ.get('GUISRV_DUMP') else pixels): command += ['--expect-pixel', f'{x}:{y}={rgb:#x}']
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


    def test_a_request_with_more_glyphs_than_the_sgc_fifo_holds_loses_nothing(self):
        # Ten labels of twenty letters at (400, 20) + (0, 20 * n): a lit and an unlit pixel of the first and
        # the last glyph of the last row (the glyphs late in the request are the ones a short write would drop).
        # Glyph n is at label n // 20, column n % 20. The FIFO takes 256 words per call, so a request cut there
        # mid-command (glyph 63 for the first cut, glyph 127 for the second) shows which glyphs were lost.
        pixels = []
        for n in (0, 62, 63, 64, 126, 127, 128, 199):
            pixels += glyph_points('i', 400 + (n % 20) * 8, 20 + (n // 20) * 20, 0, FACE)
        self.run_guest('guischeck m\\n', frames=400, running=True, pixels=pixels)

    def test_truetype_text_is_drawn_through_the_glyph_cache(self):
        # The label "A", U+00E9, "A" at (310, 310) in the font of make_test_ttf (16 px: scale 0.016, ascent 13).
        # 'A' is the square 12.8 px wide with the line top at its top: the first row has 0.8 coverage (alpha 204,
        # ramp step 6 of 8 between black and the face color: 24), the rest is solid (step 7: black). U+00E9 is
        # not in the ASCII cache: it is rendered when drawn (JIT), at x+14, from row 6, columns 2..7 solid.
        # The second 'A' starts after both advances (14 + 11).
        self.run_guest('guischeck f\\n', frames=900, running=True, pixels=[
            (315, 315, 0x000000), (315, 310, 0x181818), (310 + 14, 310 + 3, FACE),  # first A: solid, edge row; gap
            (310 + 14 + 4, 310 + 9, 0x000000), (310 + 14 + 10, 310 + 2, FACE),       # é: solid; outside its box
            (310 + 25 + 5, 310 + 5, 0x000000),                                         # second A
            (310 + 40, 310 + 5, FACE)])                                                # past the text


if __name__ == '__main__':
    unittest.main()
