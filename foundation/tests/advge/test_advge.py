"""advge: the script core on the host, the image tool, and the engine in Foundation (testbench).

Run python -m unittest discover -s foundation/tests/advge -v. The host tests need a host C compiler; the
guest tests need src32_testbench and Clang (see tests/shell). The screen is read with --expect-pixel
(ADVGE_DUMP=<path>.ppm writes the frame buffer instead of checking it).
"""
import array
import importlib.util
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(HERE.parent / 'shell'))
_spec = importlib.util.spec_from_file_location('aimg', ROOT / 'tools/advge/aimg.py')
aimg = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(aimg)
_demo_spec = importlib.util.spec_from_file_location('advge_demo', ROOT / 'foundation/lib/advge/demo/make_demo.py')
demo = importlib.util.module_from_spec(_demo_spec)
_demo_spec.loader.exec_module(demo)

ENTER, ESC, DOWN = 0x28, 0x29, 0x51
WINDOW, HOT, BUTTON = 0x101840, 0x5068C8, 0x28346E


FONT = (ROOT / 'assets/unifont-bmp.chr').read_bytes()


def glyph_points(ch, x, y, on, off):
    """One lit and one unlit pixel of the 8x16 Unifont glyph drawn with its top left at (x, y)."""
    rows = [FONT[ord(ch) * 32 + r * 2] for r in range(16)]
    lit = next((r, c) for r in range(16) for c in range(8) if rows[r] & (0x80 >> c))
    dark = next((r, c) for r in range(16) for c in range(8) if not rows[r] & (0x80 >> c))
    return [(x + lit[1], y + lit[0], on), (x + dark[1], y + dark[0], off)]


def rgb(color):
    """The CLUT RGB of an image color as the engine shows it."""
    r, g, b = aimg.palette()[aimg.index(*color) - aimg.IMAGE_BASE]
    return r << 16 | g << 8 | b


# ---- the host ----

SCRIPT = '''\
title "テスト"
character e "エイ" color #ff8080
image bg room = "room.aim"
image e happy = "eh.aim"
image e sad = "es.aim"
default score = 0
default name = "太郎"

label start:
    scene bg room with fade
    show e happy at left
    e "やあ [name]、[score] 点。"
    "かっこ [[x]"
    $ score += 2
    menu:
        e "どうする？"
        "はい":
            $ score = score * 10
            jump yes
        "隠れた選択肢" if score > 100:
            "見えない"
        "いいえ":
            "いいえ"
    call sub
    if score == 20:
        "20"
    elif score > 0:
        "正 [n]"
    else:
        "ほか"
    $ i = 0
    while i < 2:
        $ i += 1
        "ループ [i]"
    mode nvl
    nvl clear
    pause 30
    hide e with fade
    "即席" "[name] です"
    return

label sub:
    $ n = len("あいう") + max(3, 4) + rand(1)
    show e sad
    return

label yes:
    "はい [score]"
'''


class HostTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cc = os.environ.get('HOST_CC') or shutil.which('cc') or shutil.which('gcc') or shutil.which('clang')
        if not cc:
            raise unittest.SkipTest('host C compiler required')
        cls.temp = tempfile.TemporaryDirectory(prefix='advge-host-')
        cls.dir = Path(cls.temp.name)
        cls.exe = cls.dir / ('host.exe' if os.name == 'nt' else 'host')
        subprocess.run([cc, '-std=c99', '-Wall', '-Wextra', '-Werror', '-D_CRT_SECURE_NO_WARNINGS', '-O1',
                        '-I', str(ROOT / 'foundation/include'), str(HERE / 'host.c'),
                        str(ROOT / 'foundation/lib/advge/script.c'), '-o', str(cls.exe)],
                       check=True, capture_output=True, text=True, timeout=120)

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def run_script(self, text, choices=''):
        path = self.dir / f'{self.id().split(".")[-1]}.adv'
        path.write_text(text, encoding='utf-8')
        result = subprocess.run([str(self.exe), str(path), choices], capture_output=True, timeout=60)
        self.assertEqual(result.returncode, 0, result.stderr)
        return result.stdout.decode('utf-8').splitlines()

    def test_menu_jump_and_interpolation(self):
        self.assertEqual(self.run_script(SCRIPT, '0'), [
            'scene bg room with fade', 'show e happy pos 1', 'say エイ: やあ 太郎、0 点。', 'say -: かっこ [x]',
            'caption どうする？', 'choice 0: はい', 'choice 1: いいえ', 'choose 0', 'say -: はい 20', 'end'])

    def test_call_if_while_and_modes(self):
        self.assertEqual(self.run_script(SCRIPT, '1')[7:], [
            'choose 1', 'say -: いいえ', 'show e sad pos 0', 'say -: 正 7',  # len 3 + max 4 + rand(1) = 0
            'say -: ループ 1', 'say -: ループ 2', 'mode 1', 'nvl clear', 'pause 30', 'hide e with fade',
            'say 即席: 太郎 です', 'end'])

    def test_save_and_load_resume_the_statement(self):
        # save at the menu, choose "いいえ", load: the menu comes again with the saved variables
        out = self.run_script(SCRIPT, 's1l0')
        loaded = out.index('loaded ' + out[0].split()[1])
        self.assertEqual(out[loaded + 1:loaded + 5], ['scene bg room with fade', 'show e happy pos 1',
                                                      'say エイ: やあ 太郎、0 点。', 'say -: かっこ [x]'])
        self.assertEqual(out[-2:], ['say -: はい 20', 'end'])

    def test_hidden_choices_and_empty_menu(self):
        out = self.run_script('label start:\n    menu:\n        "a" if false:\n            "x"\n    "after"\n')
        self.assertEqual(out, ['say -: after', 'end'])

    def test_return_from_the_outermost_label_ends(self):
        self.assertEqual(self.run_script('label start:\n    return\n    "never"\n'), ['end'])

    def test_music_statements(self):
        out = self.run_script('label start:\n    play music "bgm/a.sgub"\n    stop music\n    "a"\n')
        self.assertEqual(out, ['music bgm/a.sgub', 'music stop', 'say -: a', 'end'])

    def test_compile_errors_name_the_line(self):
        cases = [
            ('label start:\n    play "a.sgub"\n', 'error 2: play music "file.sgub"'),
            ('label start:\n    play music a\n', 'error 2: play music "file.sgub"'),
            ('label start:\n    stop\n', 'error 2: stop music'),
            ('label start:\n    "a"\n    bogus "b"\n', 'error 3: unknown statement: bogus'),
            ('label start:\n    jump nowhere\n', 'error 2: unknown label: nowhere'),
            ('label start:\n    show ghost\n', 'error 2: unknown image: ghost'),
            ('label other:\n    "a"\n', 'error 0: no label start'),
            ('label start:\n    "a\n', 'error 2: unterminated string'),
            ('label start:\n\t"a"\n', 'error 2: tab in indentation'),
            ('label start:\n    if 1\n        "a"\n', 'error 2: missing : at the end of the line'),
            ('label start:\n    menu:\n    "a"\n', 'error 2: menu needs choices'),
            ('label start:\n    $ x = (1 + \n', 'error 2: expression expected'),
            ('label start:\n    "a"\n      "b"\n', 'error 3: unexpected indentation'),
            ('label start:\n    $ and = 1\n', 'error 2: reserved word used as a variable: and'),
        ]
        for text, expected in cases:
            with self.subTest(expected=expected):
                self.assertEqual(self.run_script(text), [expected])

    def test_runtime_error_names_the_line(self):
        self.assertEqual(self.run_script('label start:\n    $ x = 0\n    $ y = 1 / x\n'),
                         ['runtime error 3: division by zero'])

    def test_endless_loop_is_stopped(self):
        out = self.run_script('label start:\n    while true:\n        $ x += 1\n')
        self.assertTrue(out[0].startswith('runtime error 3: too many statements'), out)  # the loop body

    def test_operators(self):
        out = self.run_script('label start:\n'
                              '    $ a = 7 % 3 * -2 + 10 / 3\n'           # 1 * -2 + 3 = 1
                              '    $ s = "x" + 1 + 2\n'                   # strings join left to right
                              '    $ t = not (1 < 2 and 2 >= 3) or 0\n'   # 1
                              '    $ u = "あ" == "あ"\n'
                              '    $ v = int("42") + abs(-3) + min(5, 2)\n'
                              '    "[a] [s] [t] [u] [v] [w]"\n')
        self.assertEqual(out, ['say -: 1 x12 1 1 47 0', 'end'])

    def test_demo_compiles(self):
        out = self.run_script((ROOT / 'foundation/lib/advge/demo/main.adv').read_text(encoding='utf-8'), '0')
        self.assertEqual(out[0], 'scene bg sky with fade')
        self.assertEqual(out[-1], 'end')


class ImageTests(unittest.TestCase):
    def test_packbits_round_trip(self):
        for data in (b'', b'a', b'aa', b'ab' * 200, bytes(range(256)) * 3, b'\x00' * 1000 + b'xyz'):
            self.assertEqual(aimg.unpackbits(aimg.packbits(data), len(data)), data)

    def test_encode_decode_and_palette(self):
        pixels = bytes(aimg.index(255, 0, 0) for _ in range(12))
        data = aimg.encode(4, 3, pixels, transparent=True)
        self.assertEqual(data[:4], b'AIM1')
        self.assertEqual(aimg.decode(data), (4, 3, True, pixels))
        self.assertEqual(len(aimg.palette()), 240)
        self.assertEqual(aimg.index(255, 255, 255), 255)
        self.assertEqual(aimg.index(0, 0, 0), 16)

    def test_quantize_marks_transparency(self):
        rgba = bytes((255, 0, 0, 255, 0, 0, 0, 0))
        pixels, transparent = aimg.quantize(2, 1, rgba, dither=False)
        self.assertTrue(transparent)
        self.assertEqual(pixels, bytes((aimg.index(255, 0, 0), 0)))


# ---- the guest ----

def solid(width, height, color):
    return aimg.encode(width, height, bytes((aimg.index(*color),)) * (width * height))


def peak(audio, first, last):
    """The largest sample of the frames first..last-1 (800 stereo frames each at 48 kHz)."""
    return max(map(abs, audio[first * 1600:last * 1600]), default=0)


MUSIC_GAME = '''\
label start:
    play music "theme.sgub"
    "one"
    stop music
    "two"
'''


def ring(size, color):
    """A square with a transparent middle."""
    c = aimg.index(*color)
    px = bytearray(size * size)
    for y in range(size):
        for x in range(size):
            if not (size // 4 <= x < size * 3 // 4 and size // 4 <= y < size * 3 // 4):
                px[y * size + x] = c
    return aimg.encode(size, size, bytes(px), transparent=True)


RED, BLUE, GREEN = (255, 0, 0), (0, 0, 255), (0, 255, 0)
GAME = '''\
title "テスト"
image bg a = "a.aim"
image bg b = "b.aim"
image dot = "dot.aim"
label start:
    scene bg a
    show dot at left
    menu:
        "one":
            $ x = 1
        "two":
            $ x = 2
    if x == 2:
        scene bg b
    "done [x]"
    "second"
'''


class GuestTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        import test_shell
        cls.test_shell = test_shell
        test_shell.ShellTests.setUpClass.__func__(cls)
        volume = test_shell.fs2.Volume(bytearray(cls.disk))
        volume.mkdir('/game', parents=True)
        volume.put('/game/main.adv', GAME.encode('utf-8'))
        volume.put('/game/a.aim', solid(640, 480, RED))
        volume.put('/game/b.aim', solid(640, 480, BLUE))
        volume.put('/game/dot.aim', ring(100, GREEN))
        volume.put('/game/bad.adv', 'label start:\n    "a"\n    show nobody\n'.encode('utf-8'))
        volume.put('/game/theme.sgub', demo.theme())
        volume.put('/game/music.adv', MUSIC_GAME.encode('utf-8'))
        volume.put('/game/nomusic.adv', 'label start:\n    play music "none.sgub"\n'.encode('utf-8'))
        cls.disk = bytes(volume.img)

    @classmethod
    def tearDownClass(cls):
        cls.test_shell.ShellTests.tearDownClass.__func__(cls)

    def run_guest(self, command, frames, keys=(), pixels=(), audio=False):
        GuestTests.runs = getattr(GuestTests, 'runs', 0) + 1
        run = self.work / f"{self.id().split('.')[-1]}-{GuestTests.runs}"
        run.mkdir()
        (run / 'disk.img').write_bytes(self.disk)
        (run / 'config.yaml').write_text(
            'memory:\n  ram_mib: 16\n  vram_mib: 8\n'
            'disk:\n  - slot: 0\n    type: hdd\n    image: disk.img\n    read_only: false\n', encoding='utf-8')
        args = [str(self.harness), str(self.image), '42', '--frames', str(frames), '--dump-pcg',
                '--cpu', os.environ.get('FOUNDATION_TEST_CPU', 'cached'), '--allow-running',
                '--type', f'30={command}\\n']
        for frame, usage in keys:
            args += ['--key', f'{frame}:{usage}:1', '--key', f'{frame + 2}:{usage}:0']
        dump = os.environ.get('ADVGE_DUMP')
        if dump:
            args += ['--dump-framebuffer', dump]
        for x, y, color in ([] if dump else pixels):
            args += ['--expect-pixel', f'{x}:{y}={color:#x}']
        if audio:
            # the music scripts show no background, which the testbench's render check would reject
            args += ['--dump-audio', 'audio.raw', '--skip-render-checks']
        result = subprocess.run(args, cwd=run, capture_output=True, text=True, encoding='utf-8',
                                errors='replace', timeout=600)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        if audio:  # stereo PCM16 LE
            samples = array.array('h', (run / 'audio.raw').read_bytes())
            if sys.byteorder == 'big':
                samples.byteswap()
            return samples
        return result.stdout

    def test_check_reports_the_demo_and_errors(self):
        out = self.run_guest('advge -c /usr/share/advge/demo', 300)
        self.assertRegex(out, r'ok: \d+ statements, 3 labels')
        out = self.run_guest('advge -c /game/bad.adv', 300)
        self.assertIn('advge: /game/bad.adv:3: unknown image: nobody', out)

    def test_title_menu(self):
        # the framed menu: the window color, the first item selected
        self.run_guest('advge /game', 200, pixels=[(190, 200, WINDOW), (210, 222, HOT), (210, 254, BUTTON),
                                                   (5, 5, 0x000000)])

    def test_scene_sprite_with_color_key_and_window(self):
        # -n: no title. The background, the sprite at the left (bottom aligned: y 380..479) with its transparent
        # middle, the two choices in the middle of the screen (y 204 and 240), no message window (no caption).
        self.run_guest('advge -n /game', 220, pixels=[(5, 5, rgb(RED)), (5, 385, rgb(GREEN)), (50, 430, rgb(RED)),
                                                      (130, 210, HOT), (130, 246, BUTTON), (300, 450, rgb(RED))])

    def test_choice_by_keys_changes_the_scene(self):
        # Down then Enter picks "two": x = 2, the scene becomes b, and the say line "done 2" opens the window
        # (its text starts at (36, 352))
        self.run_guest('advge -n /game', 280, keys=[(200, DOWN), (215, ENTER)],
                       pixels=[(5, 5, rgb(BLUE)), (300, 450, WINDOW), (5, 385, rgb(BLUE))] +
                       glyph_points('d', 36, 352, 0xFFFFFF, WINDOW) + glyph_points('2', 76, 352, 0xFFFFFF, WINDOW))

    def test_music_plays_stops_and_ends_with_the_title(self):
        # the first line waits with the music on; Enter goes past `stop music`
        audio = self.run_guest('advge -n /game/music.adv', 400, audio=True)
        self.assertGreater(peak(audio, 350, 400), 500)
        audio = self.run_guest('advge -n /game/music.adv', 500, keys=[(380, ENTER)], audio=True)
        self.assertGreater(peak(audio, 300, 380), 500)
        self.assertEqual(peak(audio, 450, 500), 0)
        # Esc, "タイトルへ" (Down Down Enter): the title is silent
        audio = self.run_guest('advge /game/music.adv', 600, audio=True,
                               keys=[(150, ENTER), (350, ESC), (370, DOWN), (385, DOWN), (400, ENTER)])
        self.assertGreater(peak(audio, 250, 350), 500)
        self.assertEqual(peak(audio, 500, 600), 0)

    def test_load_restarts_the_saved_music(self):
        # save at "one", back to the title, つづきから, slot 1
        keys = [(150, ENTER), (300, ESC), (320, ENTER), (350, ENTER), (380, ESC), (400, DOWN), (415, DOWN),
                (430, ENTER), (480, DOWN), (495, ENTER), (530, ENTER)]
        audio = self.run_guest('advge /game/music.adv', 800, keys=keys, audio=True)
        self.assertEqual(peak(audio, 460, 525), 0)
        self.assertGreater(peak(audio, 700, 800), 500)

    def test_missing_music_is_a_script_error(self):
        out = self.run_guest('advge -n /game/nomusic.adv', 400, keys=[(300, ENTER)])
        self.assertIn('advge: /game/nomusic.adv:2: cannot play music: none.sgub', out)

    def test_save_and_load_through_the_menus(self):
        # pick "two", save in slot 1 (Esc, Enter, Enter), close (Esc), back to the title (Down Down Enter),
        # then つづきから (Down Enter) and slot 1 (Enter): the saved scene b comes back
        # (the title appears at about frame 100; each step has 15 frames or more)
        keys = [(150, ENTER), (180, DOWN), (195, ENTER), (230, ESC), (250, ENTER), (280, ENTER), (310, ESC),
                (330, DOWN), (345, DOWN), (360, ENTER), (400, DOWN), (415, ENTER), (450, ENTER)]
        self.run_guest('advge /game', 380, keys=keys, pixels=[(5, 5, 0), (210, 222, HOT)])  # the title again
        self.run_guest('advge /game', 520, keys=keys, pixels=[(5, 5, rgb(BLUE)), (300, 450, WINDOW)] +
                       glyph_points('d', 36, 352, 0xFFFFFF, WINDOW))


class GameImageTests(unittest.TestCase):
    """boot/build.py --game: the minimal kernel boots straight into the game."""

    def test_the_minimal_image_runs_the_game(self):
        harness = Path(os.environ.get('SRC32_TESTBENCH') or ROOT / 'target/release/src32_testbench')
        if os.name == 'nt' and not harness.suffix:
            harness = harness.with_suffix('.exe')
        if not harness.is_file():
            raise unittest.SkipTest('src32_testbench required')
        with tempfile.TemporaryDirectory(prefix='advge-game-', ignore_cleanup_errors=True) as temp:
            work = Path(temp)
            game = demo.build(work / 'game')
            command = [sys.executable, str(ROOT / 'foundation/boot/build.py'), str(work / 'out'), '--game', str(game)]
            if os.environ.get('CLANG'):
                command += ['--clang', os.environ['CLANG']]
            built = subprocess.run(command, capture_output=True, text=True, encoding='utf-8', errors='replace',
                                   timeout=900)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            (work / 'config.yaml').write_text(
                'memory:\n  ram_mib: 16\n  vram_mib: 8\n'
                'disk:\n  - slot: 0\n    type: hdd\n    image: out/foundation.img\n    read_only: false\n',
                encoding='utf-8')
            result = subprocess.run(
                [str(harness), str(work / 'out/foundation.wax'), '42', '--frames', '600', '--allow-running',
                 '--cpu', os.environ.get('FOUNDATION_TEST_CPU', 'cached'), '--key', '200:0x28:1', '--key', '202:0x28:0',
                 '--dump-audio', 'audio.raw', '--expect-pixel', f'300:450={WINDOW:#x}'],
                cwd=work, capture_output=True, text=True, encoding='utf-8', errors='replace', timeout=600)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            audio = array.array('h', (work / 'audio.raw').read_bytes())
            self.assertGreater(peak(audio, 500, 600), 500)


if __name__ == '__main__':
    unittest.main()
