"""Shell -> Uxn WAX -> Varvara console/screen/controller/file devices.

Build cargo build --release --bin src32_testbench before running this suite.
Run again with FND_MM=nommu. Temporary files must be writable on Windows.
"""
import os
from pathlib import Path
import subprocess
import sys
import unittest

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(HERE.parent / 'shell'))
import test_shell  # noqa: E402


class Rom:
    """The few Uxntal instructions these tests need, with 16-bit labels."""

    def __init__(self):
        self.mem = bytearray(0x10000)
        self.pc = 0x100

    def b(self, *bytes_):
        for value in bytes_:
            self.mem[self.pc] = value
            self.pc += 1

    def lit(self, value):
        self.b(0x80, value)

    def lit2(self, value):
        self.b(0xa0, value >> 8, value & 0xff)

    def patch2(self, at, value):
        self.mem[at] = value >> 8
        self.mem[at + 1] = value & 0xff

    def jci(self, target):
        self.b(0x20)
        rel = (target - (self.pc + 2)) & 0xffff
        self.b(rel >> 8, rel & 0xff)

    def data(self, payload):
        start = self.pc
        for value in payload:
            self.mem[self.pc] = value
            self.pc += 1
        return start


def hello_rom():
    rom = Rom()
    rom.lit2(0)  # patched to the string below
    loop = rom.pc
    rom.b(0x94)             # LDAk
    rom.b(0x80, 0x18, 0x17)  # .Console/write DEO
    rom.b(0x21)             # INC2
    rom.b(0x94)             # LDAk
    rom.jci(loop)           # ?&loop
    rom.b(0x22)             # POP2
    rom.b(0x80, 0x80, 0x80, 0x0f, 0x17)  # #80 .System/state DEO
    rom.b(0x00)
    text = rom.data(b'Hello, Uxn!\n\x00')
    rom.patch2(0x101, text)
    return bytes(rom.mem[0x100:rom.pc])


def screen_rom():
    rom = Rom()
    for port in (0x08, 0x0a, 0x0c):  # System/r,g,b: color0 black, color1 white
        rom.lit2(0x0f0f)
        rom.lit(port)
        rom.b(0x37)                  # DEO2
    rom.lit2(10)
    rom.b(0x80, 0x28, 0x37)          # .Screen/x DEO2
    rom.lit2(20)
    rom.b(0x80, 0x2a, 0x37)          # .Screen/y DEO2
    rom.b(0x80, 0x01, 0x80, 0x2e, 0x17)  # #01 .Screen/pixel DEO
    rom.b(0x00)
    return bytes(rom.mem[0x100:rom.pc])


def controller_rom():
    rom = Rom()
    rom.lit2(0)
    rom.b(0x80, 0x80, 0x37)          # .Controller/vector DEO2
    rom.b(0x00)
    handler = rom.pc
    rom.b(0x80, 0x83, 0x16)          # .Controller/key DEI
    rom.b(0x80, 0x18, 0x17)          # .Console/write DEO
    rom.b(0x80, 0x80, 0x80, 0x0f, 0x17)  # #80 .System/state DEO
    rom.b(0x00)
    rom.patch2(0x101, handler)
    return bytes(rom.mem[0x100:rom.pc])


def file_rom():
    rom = Rom()
    first = rom.pc
    rom.lit2(0)
    rom.b(0x80, 0xa8, 0x37)          # .File/name DEO2
    rom.lit2(5)
    rom.b(0x80, 0xaa, 0x37)          # .File/length DEO2
    third = rom.pc
    rom.lit2(0)
    rom.b(0x80, 0xae, 0x37)          # .File/write DEO2
    rom.b(0x80, 0x80, 0x80, 0x0f, 0x17)  # #80 .System/state DEO
    rom.b(0x00)
    name = rom.data(b'out.txt\x00')
    data = rom.data(b'hello\x00')
    rom.patch2(first + 1, name)
    rom.patch2(third + 1, data)
    return bytes(rom.mem[0x100:rom.pc])


class GuestTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        test_shell.ShellTests.setUpClass.__func__(cls)
        cls.addClassCleanup(cls.temp.cleanup)
        vol = test_shell.fs2.Volume(bytearray(cls.disk))
        vol.put('/hello.rom', hello_rom(), mode=0x24)
        vol.put('/screen.rom', screen_rom(), mode=0x24)
        vol.put('/controller.rom', controller_rom(), mode=0x24)
        vol.put('/file.rom', file_rom(), mode=0x24)
        cls.disk = bytes(vol.img)

    def run_guest(self, batches, pixels=(), frames=660, running=True):
        run = self.work / self.id().split('.')[-1]
        run.mkdir()
        (run / 'disk.img').write_bytes(self.disk)
        (run / 'config.yaml').write_text('memory:\n  ram_mib: 16\n  vram_mib: 4\n'
            'disk:\n  - slot: 0\n    type: hdd\n    image: disk.img\n    read_only: false\n',
            encoding='utf-8')
        command = [str(self.harness), str(self.image), '42', '--frames', str(frames),
                   '--cpu', os.environ.get('FOUNDATION_TEST_CPU', 'cached'), '--dump-pcg']
        if running:
            command += ['--allow-running']
        for frame, text in batches:
            command += ['--type', f'{frame}={text}']
        for x, y, rgb in pixels:
            command += ['--expect-pixel', f'{x}:{y}={rgb:#x}']
        result = subprocess.run(command, cwd=run, capture_output=True, text=True,
                                encoding='utf-8', errors='replace', timeout=900)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return result.stdout

    def test_hello_console(self):
        text = self.run_guest([(30, 'uxn /hello.rom\\n'), (240, 'echo after=$?\\n')])
        self.assertIn('Hello, Uxn!', text)
        self.assertIn('after=0', text)

    def test_screen_pixel(self):
        self.run_guest([(30, 'uxn /screen.rom\\n')], frames=360,
                       pixels=[(10, 20, 0xFFFFFF), (0, 0, 0x000000)])

    def test_controller_key(self):
        text = self.run_guest([(30, 'uxn /controller.rom\\n'), (240, 'A'),
                               (360, 'echo key=$?\\n')])
        self.assertIn('A', text)
        self.assertIn('key=0', text)

    def test_file_write(self):
        text = self.run_guest([(30, 'uxn /file.rom\\n'), (240, 'cat /out.txt\\n')])
        self.assertIn('hello', text)


if __name__ == '__main__':
    unittest.main()
