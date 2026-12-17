"""A guest on the main CPU drives the sub-CPU (doc/spec_SubCPU.md).

The C guest loads a program into the sub-CPU's SRAM, grants it one Main RAM
window, starts it and polls Main RAM and the mailbox. Running it on every CPU
microarchitecture covers the interplay of the lazily caught-up sub-CPU with
relaxed device updates and the spin-loop fast-forward.

    python -m unittest discover -s tests/subcpu_guest -v

CLANG and SRC32_TESTBENCH override executable discovery.
"""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
DRIVER = ROOT / 'tools' / 'llvm-src32' / 'driver.py'
SDK_INCLUDE = ROOT / 'sdk' / 'cpt32' / 'include'
CPUS = ('scalar', 'cached', 'cached-relaxed', 'pipeline')


def reg(op, rd, rs1, rs2):
    return op << 26 | rd << 21 | rs1 << 16 | rs2 << 11


def imm(op, rd, rs1, value):
    return op << 26 | rd << 21 | rs1 << 16 | value & 0xFFFF


def sub_program():
    """Sum 1..100 into Main RAM through the window, then echo 2 * M2S[0]."""
    words = []
    words += [imm(0x3C, 6, 0, 0x0400), imm(0x3D, 6, 0, 0xFFFF)]   # R6 = ports
    words += [imm(0x3C, 7, 0, 0x0000), imm(0x3D, 7, 0, 0x0001)]   # R7 = window
    words += [imm(0x04, 1, 0, 0), imm(0x04, 2, 0, 100)]
    loop = len(words)
    words += [reg(0x03, 1, 1, 2), imm(0x04, 2, 2, -1)]
    words.append(imm(0x08, 0, 2, (loop - (len(words) + 1)) * 4))  # BNE R2, R0
    words.append(imm(0x02, 1, 7, 0))                               # ST [R7], R1
    poll = len(words)
    words.append(imm(0x01, 3, 6, 0))                               # LD R3, PENDING
    words.append(imm(0x07, 0, 3, (poll - (len(words) + 1)) * 4))   # BEQ R3, R0
    words += [imm(0x01, 4, 6, 0x20), reg(0x03, 4, 4, 4), imm(0x02, 4, 6, 0x40)]
    words += [imm(0x04, 5, 0, 1), imm(0x02, 5, 6, 0x60), 0xFC000000]
    return words


GUEST = r'''
#include <cpt32/bmc.h>
#include <cpt32/mmio.h>
#include <cpt32/subcpu.h>
#include <stdint.h>
static const uint32_t program[] = {%s};
int main(void) {
  if (!bmc_has_subcpu()) return 1;
  if (CPT32_MMIO32(SUBCPU_ID) != SUBCPU_ID_VALUE) return 2;
  volatile uint32_t *flag = (volatile uint32_t *)0x00C00000u;
  *flag = 0;
  for (unsigned i = 0; i < sizeof program / 4u; i++)
    CPT32_MMIO32(SUBCPU_SRAM_BASE + 4u * i) = program[i];
  CPT32_MMIO32(SUBCPU_WINDOW(0) + 0u) = 0x00010000u;
  CPT32_MMIO32(SUBCPU_WINDOW(0) + 4u) = 0x00C00000u;
  CPT32_MMIO32(SUBCPU_WINDOW(0) + 8u) = 0x1000u;
  CPT32_MMIO32(SUBCPU_WINDOW(0) + 12u) = SUBCPU_WINDOW_R | SUBCPU_WINDOW_W;
  CPT32_MMIO32(SUBCPU_CONTROL) = 1u;
  while (*flag == 0u) {
  }
  if (*flag != 5050u) return 3;
  CPT32_MMIO32(SUBCPU_M2S(0)) = 21u;
  CPT32_MMIO32(SUBCPU_DOORBELL) = 1u;
  while ((CPT32_MMIO32(SUBCPU_S2M_STATUS) & 1u) == 0u) {
  }
  if (CPT32_MMIO32(SUBCPU_S2M(0)) != 42u) return 4;
  CPT32_MMIO32(SUBCPU_S2M_ACK) = 1u;
  return 42;
}
'''


def find_testbench():
    suffix = '.exe' if os.name == 'nt' else ''
    if os.environ.get('SRC32_TESTBENCH'):
        return Path(os.environ['SRC32_TESTBENCH'])
    for profile in ('release', 'debug'):
        candidate = ROOT / 'target' / profile / ('src32_testbench' + suffix)
        if candidate.is_file():
            return candidate
    return None


CLANG = os.environ.get('CLANG') or shutil.which('clang')


@unittest.skipUnless(find_testbench() and CLANG, 'needs src32_testbench and Clang')
class GuestDrivesSubCpuTests(unittest.TestCase):
    def test_every_cpu_sees_the_sub_cpu_work(self):
        with tempfile.TemporaryDirectory(prefix='subcpu-guest-') as directory:
            work = Path(directory)
            source = work / 'guest.c'
            body = ', '.join(f'0x{word:08X}u' for word in sub_program())
            source.write_text(GUEST % body, encoding='utf-8')
            image = work / 'guest.wax'
            build = subprocess.run(
                [sys.executable, str(DRIVER), '--clang', CLANG, str(source),
                 '-I', str(SDK_INCLUDE), '-O1', '-o', str(image)],
                cwd=work, capture_output=True, text=True, timeout=300)
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            (work / 'config.yaml').write_text('subcpu:\n  enabled: true\n', encoding='utf-8')
            for cpu in CPUS:
                with self.subTest(cpu=cpu):
                    run = subprocess.run(
                        [str(find_testbench()), str(image), '42', '--cpu', cpu, '--frames', '4'],
                        cwd=work, capture_output=True, text=True, timeout=300)
                    self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
                    self.assertIn('PASS:', run.stdout)


if __name__ == '__main__':
    unittest.main()
