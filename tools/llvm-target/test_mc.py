"""The SRC32 LLVM target's assembler must agree with tools/asm/asm.py.

Needs an llvm-mc built with the SRC32 target (llvm-project, branch src32);
point SRC32_LLVM_MC at it. The tests skip when it is not set.
"""

import os
import re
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
EM_SRC32 = 0x5332

R_SRC32 = {
    "NONE": 0, "32": 1, "PC32": 2, "16": 3, "8": 4, "BR16": 5, "CALL16": 6, "HI16": 7,
    "LO16": 8, "PCREL_HI16": 9, "PCREL_LO16": 10, "GOT16": 11, "GOT_HI16": 12,
    "GOT_LO16": 13, "GOTOFF_HI16": 14, "GOTOFF_LO16": 15, "S_BR8": 16, "S_CALL12": 17,
    "PLT32": 18, "TPREL_HI16": 32, "TPREL_LO16": 33, "TPREL16": 34, "GOT_TPREL16": 35,
    "GOT_TLSGD16": 36,
}


def mc(source: str, *args: str, cpu: str = "cpt32-dispatch") -> subprocess.CompletedProcess:
    return subprocess.run(
        [LLVM_MC, "-triple=src32", f"-mcpu={cpu}", *args],
        input=source, capture_output=True, text=True,
    )


def assemble_obj(source: str, cpu: str = "cpt32-dispatch") -> Elf32BE:
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp) / "a.o"
        proc = mc(source, "-filetype=obj", "-o", str(out), cpu=cpu)
        if proc.returncode != 0:
            raise AssertionError(proc.stderr)
        return Elf32BE(out.read_bytes())


@unittest.skipUnless(LLVM_MC, "SRC32_LLVM_MC is not set")
class McMatchesAsmPy(unittest.TestCase):
    def test_every_instruction_form(self):
        source = (HERE / "mc_all.a").read_text(encoding="utf-8")
        with tempfile.TemporaryDirectory() as tmp:
            ref = Path(tmp) / "ref.bin"
            subprocess.run([sys.executable, str(ROOT / "tools/asm/asm.py"), str(HERE / "mc_all.a"), "-o", str(ref)],
                           check=True, capture_output=True)
            expected = ref.read_bytes()
        elf = assemble_obj(source)
        self.assertEqual(elf.machine, EM_SRC32)
        actual = elf.section(".text").data
        self.assertEqual(len(actual), len(expected))
        # Report the first differing instruction rather than a wall of bytes.
        for off in range(0, len(expected), 2):
            if actual[off:off + 2] != expected[off:off + 2]:
                self.fail(f"first difference at offset {off:#x}: llvm {actual[off:off+4].hex()} asm.py {expected[off:off+4].hex()}")
        self.assertEqual(actual, expected)


OBJDUMP = os.environ.get("SRC32_LLVM_OBJDUMP") or which_src32("llvm-objdump")


def disassemble(obj: bytes, start: int, stop: int, cpu: str, extra=()) -> list[str]:
    """The instructions of .text between two addresses, one text per line."""
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "a.o"
        path.write_bytes(obj)
        proc = subprocess.run(
            [OBJDUMP, "-d", "--no-show-raw-insn", f"--mcpu={cpu}", *extra,
             f"--start-address={start}", f"--stop-address={stop}", str(path)],
            capture_output=True, text=True, check=True)
    lines = []
    for line in proc.stdout.splitlines():
        m = re.match(r"^\s+[0-9a-f]+:\s*\t(.*)$", line)
        if m:
            lines.append(m.group(1).split("<")[0].strip())
    return lines


def object_bytes(source: str, cpu: str = "cpt32-dispatch") -> bytes:
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp) / "a.o"
        proc = mc(source, "-filetype=obj", "-o", str(out), cpu=cpu)
        if proc.returncode != 0:
            raise AssertionError(proc.stderr)
        return out.read_bytes()


@unittest.skipUnless(LLVM_MC and OBJDUMP, "SRC32_LLVM_MC and SRC32_LLVM_OBJDUMP are not both set")
class Disassembler(unittest.TestCase):
    CPU = "cpt32-dispatch"

    def test_disassembly_reassembles_to_the_same_bytes(self):
        source = (HERE / "mc_all.a").read_text(encoding="utf-8")
        obj = object_bytes(source)
        elf = Elf32BE(obj)
        text = elf.section(".text").data
        short_at = next(v for n, v, *_ in elf.symbols() if n == "shortcode")

        normal = disassemble(obj, 0, short_at, self.CPU)
        self.assertEqual(len(normal), short_at // 4)
        short = disassemble(obj, short_at, len(text), self.CPU, ["--mattr=+short-disasm"])
        self.assertEqual(len(short), (len(text) - short_at) // 2)

        # Reassemble: a branch prints as its raw displacement, which the
        # assembler takes back as written.
        again = object_bytes("\n".join(normal + short) + "\n")
        self.assertEqual(Elf32BE(again).section(".text").data, text)

    def test_branch_targets_are_symbolic(self):
        obj = object_bytes("a: BEQ R1, R2, b\n NOP\nb: JAL a\n")
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "a.o"
            path.write_bytes(obj)
            out = subprocess.run([OBJDUMP, "-d", str(path)], capture_output=True, text=True, check=True).stdout
        self.assertIn("BEQ R1, R2, 0x4 <b>", out)
        self.assertIn("JAL -0xc <a>", out)


def reloc_set(source: str, section: str = ".text", cpu: str = "cpt32"):
    elf = assemble_obj(source, cpu)
    names = [s[0] for s in elf.symbols()]
    if all(s.name != ".rela" + section for s in elf.sections):
        return []
    return [(r.offset, r.type, names[r.sym], r.addend) for r in elf.relocations(section)]


@unittest.skipUnless(LLVM_MC, "SRC32_LLVM_MC is not set")
class Relocations(unittest.TestCase):
    """The relocation numbers and the operators of doc/spec_ABI.md section 7."""

    def test_absolute_address(self):
        got = reloc_set("LDIH R12, %hi(ext)\nLDIL R12, %lo(ext)\nJALR R12\n")
        self.assertEqual(got, [(0, R_SRC32["HI16"], "ext", 0), (4, R_SRC32["LO16"], "ext", 0)])

    def test_bare_symbol_in_ldih_ldil_is_hi_lo(self):
        got = reloc_set("LDIH R1, ext+8\nLDIL R1, ext+8\n")
        self.assertEqual(got, [(0, R_SRC32["HI16"], "ext", 8), (4, R_SRC32["LO16"], "ext", 8)])

    def test_calls_and_branches(self):
        got = reloc_set("JAL ext\nBEQ R1, R2, ext\nJMP ext\nJMP %call(ext)\n")
        self.assertEqual([t for _, t, _, _ in got],
                         [R_SRC32["CALL16"], R_SRC32["BR16"], R_SRC32["BR16"], R_SRC32["CALL16"]])

    def test_got_pointer_and_got_slot(self):
        got = reloc_set(
            "JAL .+4\n"
            "LDIH R1, %pcrel_hi(_GLOBAL_OFFSET_TABLE_)\n"
            "LDIL R1, %pcrel_lo(_GLOBAL_OFFSET_TABLE_ + 4)\n"
            "ADD R1, R1, R31\n"
            "LD R12, [R1 + %got(ext)]\n"
            "LDIH R2, %gotoff_hi(ext)\nLDIL R2, %gotoff_lo(ext)\n")
        self.assertEqual(got, [
            (4, R_SRC32["PCREL_HI16"], "_GLOBAL_OFFSET_TABLE_", 0),
            (8, R_SRC32["PCREL_LO16"], "_GLOBAL_OFFSET_TABLE_", 4),
            (16, R_SRC32["GOT16"], "ext", 0),
            (20, R_SRC32["GOTOFF_HI16"], "ext", 0),
            (24, R_SRC32["GOTOFF_LO16"], "ext", 0),
        ])

    def test_tls(self):
        got = reloc_set(
            "ADDI R1, R30, %tprel(x)\nLDIH R1, %tprel_hi(x)\nLDIL R1, %tprel_lo(x)\n"
            "LD R1, [R2 + %got_tprel(x)]\nADDI R1, R2, %got_tlsgd(x)\n")
        self.assertEqual([t for _, t, _, _ in got], [
            R_SRC32["TPREL16"], R_SRC32["TPREL_HI16"], R_SRC32["TPREL_LO16"],
            R_SRC32["GOT_TPREL16"], R_SRC32["GOT_TLSGD16"]])

    def test_short_mode(self):
        got = reloc_set("S.BZ R1, ext\nS.JAL ext\n")
        self.assertEqual([t for _, t, _, _ in got], [R_SRC32["S_BR8"], R_SRC32["S_CALL12"]])

    def test_data_words(self):
        got = reloc_set(".long ext\n.short ext\n.byte ext\n.long ext - .\n.long ext@plt\n")
        self.assertEqual([t for _, t, _, _ in got], [
            R_SRC32["32"], R_SRC32["16"], R_SRC32["8"], R_SRC32["PC32"], R_SRC32["PLT32"]])

    def test_a_label_in_the_same_section_needs_no_relocation(self):
        got = reloc_set("start: NOP\nBEQ R1, R2, start\nJAL start\nJMPS start\n")
        self.assertEqual(got, [])

    def test_a_word_is_big_endian(self):
        elf = assemble_obj(".long 0x01020304\n.short 0x0506\n.byte 7\n")
        self.assertEqual(elf.section(".text").data, bytes([1, 2, 3, 4, 5, 6, 7]))


@unittest.skipUnless(LLVM_MC, "SRC32_LLVM_MC is not set")
class Diagnostics(unittest.TestCase):
    def fails(self, source: str, message: str, cpu: str = "generic"):
        proc = mc(source, "-filetype=obj", "-o", os.devnull, cpu=cpu)
        self.assertNotEqual(proc.returncode, 0, source)
        self.assertIn(message, proc.stderr)

    def test_immediate_out_of_range(self):
        self.fails("ADDI R1, R2, 40000\n", "16-bit signed")
        self.fails("LD R1, [R2 + 70000]\n", "16-bit signed")
        self.fails("SYSCALL 300\n", "0..255", cpu="cpt32")

    def test_branch_out_of_range(self):
        self.fails("x: BEQ R1, R2, y\n.space 70000\ny: NOP\n", "branch offset out of range")

    def test_extension_needed(self):
        self.fails("FADD R1, R2, R3\n", "extension")
        self.fails("S.MOV R1, R2\n", "extension")
        self.fails("CAS R1, [R2], R3, R4\n", "extension")
        # And every one of them assembles for the console CPU.
        proc = mc("FADD R1, R2, R3\nS.MOV R1, R2\nCAS R1, [R2], R3, R4\n", "-filetype=obj", "-o", os.devnull, cpu="cpt32")
        self.assertEqual(proc.returncode, 0, proc.stderr)

    def test_symbol_needs_an_operator(self):
        self.fails("ADDI R1, R2, ext\n", "relocation operator")

    def test_short_registers(self):
        self.fails("S.ADD R1, R2, R20\n", "invalid operand", cpu="cpt32")


if __name__ == "__main__":
    unittest.main()
