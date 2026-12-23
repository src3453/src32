"""POST screen of the C BIOS on src32_testbench: the Main CPU / Sub CPU lines.

The BIOS reads the BMC FEATURES register (doc/spec_BMC_DMAC.md) and prints the
sub-CPU line from the registers of doc/spec_SubCPU.md only when it is present.
The testbench program is a single HALT word, so the BIOS takes the RAM boot
after the 120-frame POST hold.

    python -m unittest discover -s bios -v

SRC32_TESTBENCH overrides the executable; the test is skipped without one.
"""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
ROM = ROOT / 'assets' / 'bios.rom'
FRAMES = 130


def find_testbench():
    suffix = '.exe' if os.name == 'nt' else ''
    if os.environ.get('SRC32_TESTBENCH'):
        return Path(os.environ['SRC32_TESTBENCH'])
    for profile in ('release', 'debug'):
        candidate = ROOT / 'target' / profile / ('src32_testbench' + suffix)
        if candidate.is_file():
            return candidate
    return None


def post_screen(testbench, config_extra):
    with tempfile.TemporaryDirectory(prefix='bios-post-') as directory:
        work = Path(directory)
        (work / 'program.bin').write_bytes(bytes([0xFC, 0, 0, 0]))
        (work / 'config.yaml').write_text(
            f'bios:\n  image: "{ROM.as_posix()}"\n{config_extra}', encoding='utf-8')
        result = subprocess.run(
            [str(testbench), 'program.bin', '--allow-running', '--frames', str(FRAMES), '--dump-pcg'],
            cwd=work, capture_output=True, text=True, timeout=300, check=True)
    lines = result.stdout.splitlines()
    begin = lines.index('PCG SCREEN BEGIN')
    end = lines.index('PCG SCREEN END')
    return [line.rstrip() for line in lines[begin + 1:end]]


@unittest.skipUnless(find_testbench(), 'build src32_testbench or set SRC32_TESTBENCH')
class PostCpuLinesTests(unittest.TestCase):
    def test_sub_cpu_absent(self):
        screen = post_screen(find_testbench(), '')
        self.assertEqual(screen[1], 'Main CPU: SRC32 @48MHz')
        self.assertEqual(screen[2], 'Sub CPU: none')
        self.assertIn('POST OK', screen)

    def test_main_clock_follows_config(self):
        for mhz in ('100', '33.5'):
            with self.subTest(mhz=mhz):
                screen = post_screen(find_testbench(), f'cpu:\n  clock_mhz: {mhz}\n')
                self.assertEqual(screen[1], f'Main CPU: SRC32 @{mhz}MHz')
                self.assertIn('POST OK', screen)

    def test_sub_cpu_present(self):
        screen = post_screen(find_testbench(), 'subcpu:\n  enabled: true\n')
        self.assertEqual(screen[1], 'Main CPU: SRC32 @48MHz')
        self.assertEqual(screen[2], 'Sub CPU: SRC32u @12MHz SRAM=64K OK')
        self.assertIn('POST OK', screen)


if __name__ == '__main__':
    unittest.main()
