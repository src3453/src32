"""The SRC32 lld target: relocations, thunks and the layout it produces.

Needs llvm-mc and ld.lld built with the SRC32 target (llvm-project, branch
src32): SRC32_LLVM_MC and SRC32_LLD. The run tests also need src32_testbench
(SRC32_TESTBENCH, or target/release). Tests skip when a tool is missing.
"""

import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))
from elfutil import Elf32BE, which_src32  # noqa: E402

LLVM_MC = os.environ.get("SRC32_LLVM_MC") or which_src32("llvm-mc")
LLD = os.environ.get("SRC32_LLD") or which_src32("ld.lld")
TESTBENCH = os.environ.get("SRC32_TESTBENCH") or str(ROOT / "target" / "release" / "src32_testbench.exe")
if not Path(TESTBENCH).exists():
    TESTBENCH = str(ROOT / "target" / "release" / "src32_testbench")

SCRIPT = """SECTIONS {
  . = 0;
  .text : { *(.text.start) *(.text .text.*) }
  .data : { *(.data .data.*) }
}
"""

FAR_CALL = """\
        .section .text.start,"ax"
        .globl  _start
_start:
        JAL     far
        LDIH    R1, %hi(out)
        LDIL    R1, %lo(out)
        ST      [R1 + 0], R2
        LD      R3, [R1 + 8]
        ST      [R1 + 12], R3
        HALT
        .text
        .space  0x20000
        .globl  far
far:
        ADDI    R2, R0, 0x5a
        JR      R31
        .data
out:    .long   0
        .long   _start
        .long   far
        .long   0
"""


@unittest.skipUnless(LLVM_MC and LLD, "SRC32_LLVM_MC and SRC32_LLD are not set")
class Linking(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.dir = Path(self.tmp.name)

    def link(self, source, *args, cpu="cpt32", script=SCRIPT, name="a.elf"):
        src = self.dir / "a.s"
        src.write_text(source)
        obj = self.dir / "a.o"
        subprocess.run([LLVM_MC, "-triple=src32", f"-mcpu={cpu}", "-filetype=obj", str(src), "-o", str(obj)],
                       check=True)
        ld = self.dir / "a.ld"
        ld.write_text(script)
        out = self.dir / name
        proc = subprocess.run([LLD, "-m", "elf32src32", "-T", str(ld), "-z", "noseparate-code", str(obj),
                               "-o", str(out), *args], capture_output=True, text=True)
        return proc, out

    def symbols(self, path):
        return {name: value for name, value, *_ in Elf32BE(path.read_bytes()).symbols()}

    def test_links_an_src32_executable(self):
        proc, out = self.link(FAR_CALL)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        elf = Elf32BE(out.read_bytes())
        self.assertEqual(elf.machine, 0x5332)
        self.assertEqual(self.symbols(out)["_start"], 0)

    def test_hi_lo_and_data_words_are_big_endian(self):
        proc, out = self.link(FAR_CALL)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        sym = self.symbols(out)
        data = Elf32BE(out.read_bytes()).section(".data").data
        far = int.from_bytes(data[8:12], "big")
        self.assertEqual(far, sym["far"])
        text = Elf32BE(out.read_bytes()).section(".text").data
        # LDIH / LDIL at offsets 4 and 8 hold the halves of &out in their low 16 bits
        hi = int.from_bytes(text[4:8], "big") & 0xFFFF
        lo = int.from_bytes(text[8:12], "big") & 0xFFFF
        self.assertEqual(hi << 16 | lo, sym["out"])

    def test_far_call_goes_through_a_thunk(self):
        proc, out = self.link(FAR_CALL)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn("__SRC32Thunk_far", self.symbols(out))

    def test_near_call_has_no_thunk(self):
        proc, out = self.link(FAR_CALL.replace("        .space  0x20000\n", ""))
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertNotIn("__SRC32Thunk_far", self.symbols(out))

    def test_undefined_symbol_is_reported(self):
        proc, _ = self.link(".section .text.start,\"ax\"\n.globl _start\n_start: JAL nowhere\n")
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("undefined symbol: nowhere", proc.stderr)

    def test_branch_out_of_range_is_an_error(self):
        # BEQ reaches 16 bits too, but is never given a thunk
        proc, _ = self.link(".section .text.start,\"ax\"\n.globl _start\n_start: BEQ R1, R2, far\n"
                            ".text\n.space 0x20000\nfar: HALT\n")
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("relocation R_SRC32_BR16 out of range", proc.stderr)

    def test_shared_library_gets_got_and_plt_slots(self):
        lib = ".text\n.globl ext\n.type ext,@function\next: JR R31\n.data\n.globl extvar\nextvar: .long 42\n"
        app = (".section .text.start,\"ax\"\n.globl _start\n_start:\nJAL ext\n"
               "LDIH R4, %got_hi(extvar)\nLDIL R4, %got_lo(extvar)\nHALT\n")
        so = self.link(lib, "-shared", script="", name="libext.so")
        self.assertEqual(so[0].returncode, 0, so[0].stderr)
        obj = self.dir / "app.o"
        (self.dir / "app.s").write_text(app)
        subprocess.run([LLVM_MC, "-triple=src32", "-mcpu=cpt32", "-filetype=obj", str(self.dir / "app.s"),
                        "-o", str(obj)], check=True)
        exe = self.dir / "app"
        proc = subprocess.run([LLD, "-m", "elf32src32", str(obj), str(so[1]), "-o", str(exe)],
                              capture_output=True, text=True)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        elf = Elf32BE(exe.read_bytes())
        types = {r.type for r in elf.relocations(".dyn")} | {r.type for r in elf.relocations(".plt")}
        self.assertEqual(types, {65, 66})  # GLOB_DAT, JUMP_SLOT
        plt = elf.section(".plt").data
        self.assertEqual(len(plt), 16)
        # the stub ends in JR R12 so that R31 still holds the return address
        self.assertEqual(int.from_bytes(plt[12:16], "big"), 0x0B << 26 | 12 << 21)

    @unittest.skipUnless(Path(TESTBENCH).exists(), "src32_testbench is not built")
    def test_the_linked_program_runs(self):
        proc, out = self.link(FAR_CALL, "--oformat=binary", name="a.bin")
        self.assertEqual(proc.returncode, 0, proc.stderr)
        sym = self.symbols(self.link(FAR_CALL)[1])
        o = sym["out"]
        run = subprocess.run(
            [TESTBENCH, str(out), "--frames", "2", "--skip-render-checks",
             "--expect-final-mem-u8", f"{o + 3}=90",
             "--expect-final-mem-u8", f"{o + 13}=2", "--expect-final-mem-u8", f"{o + 15}={sym['far'] & 0xFF}"],
            capture_output=True, text=True, cwd=self.dir)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)


if __name__ == "__main__":
    unittest.main()
