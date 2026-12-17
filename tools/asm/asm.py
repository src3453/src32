import argparse
import functools
import sys
import os
import re
import struct
from dataclasses import dataclass

INSN_SIZE = 4
SHORT_INSN_SIZE = 2

# Relocatable objects (spec_CPU.md §7): a line of the compiler's output that
# starts the data section, the magic and the relocation types.
DATA_MARK = "; @data"
OBJECT_MAGIC = b"S32O"
RELOC_HI16 = 1
RELOC_LO16 = 2
RELOC_WORD32 = 3

REG_ALIASES = {
    "SP": 28,
    "FP": 29,
    "GP": 30,
    "LR": 31,
}
REGS = {f"R{i}": i for i in range(32)} | REG_ALIASES

OP_INFO = {
    "NOP": (0x00, "R0"),
    "LD": (0x01, "M"),
    "ST": (0x02, "M"),
    "ADD": (0x03, "R"),
    "ADDI": (0x04, "I"),
    "SUB": (0x05, "R"),
    "SLT": (0x06, "R"),
    "BEQ": (0x07, "B"),
    "BNE": (0x08, "B"),
    "JMP": (0x09, "J"),
    "JAL": (0x0A, "J"),
    "JR": (0x0B, "R1"),
    "AND": (0x0C, "R"),
    "OR": (0x0D, "R"),
    "XOR": (0x0E, "R"),
    "SLL": (0x0F, "R"),
    "SRL": (0x10, "R"),
    "SLA": (0x11, "R"),
    "SRA": (0x12, "R"),
    "SLTU": (0x17, "R"),
    "MUL": (0x18, "R"),
    "DIV": (0x19, "R"),
    "MOD": (0x1A, "R"),
    "MULH": (0x1B, "R"),
    "DIVU": (0x1C, "R"),
    "JMPS": (0x1D, "J"),
    "JALS": (0x1E, "J"),
    "JRS": (0x1F, "R1"),
    "JALR": (0x21, "R1"),
    "JALRS": (0x22, "R1"),
    "IRET": (0x20, "R0"),
    "LDB": (0x13, "M"),
    "LDH": (0x14, "M"),
    "STB": (0x15, "M"),
    "STH": (0x16, "M"),
    "LDIL": (0x3C, "I2"),
    "LDIH": (0x3D, "I2"),
    "CPUID": (0x3E, "R0"),
    # Extension D (doc/spec_CPU_dispatch.md)
    "DIS": (0x26, "DIS"),
    "HALT": (0x3F, "R0"),
    # HALT with bit 0 set: sleep until any IRQ request, even with IE = 0.
    "WAIT": (0x3F, "WAIT"),
    # Extension P (doc/spec_CPU_priv.md)
    "SYSCALL": (0x23, "SYS"),
    "MFSR": (0x24, "MFSR"),
    "MTSR": (0x25, "MTSR"),
    # Extension F (doc/spec_CPU.md section 4.7): the number is EXTR's op2.
    "FADD": (0x00, "F3"),
    "FSUB": (0x01, "F3"),
    "FMUL": (0x02, "F3"),
    "FDIV": (0x03, "F3"),
    "FABS": (0x04, "F2"),
    "FNEG": (0x05, "F2"),
    "FSQRT": (0x06, "F2"),
    "FFTS": (0x07, "F2"),
    "FSTF": (0x08, "F2"),
    "FFTU": (0x09, "F2"),
    "FUTF": (0x0A, "F2"),
    "FEQ": (0x0B, "F3"),
    "FLT": (0x0C, "F3"),
    "FLE": (0x0D, "F3"),
    "FMAD": (0x0E, "F4"),
    "FMAX": (0x0F, "F3"),
    "FMIN": (0x10, "F3"),
    # Extension a (section 4.9), also EXTR: "rd, [rs1], rs2[, rs3]".
    "CAS": (0x20, "A4"),
    "ASWAP": (0x21, "A3"),
    "AADD": (0x22, "A3"),
    "FENCE": (0x2F, "A0"),
    "S.MOV": (0x0, "SR2"),
    "S.ADD": (0x1, "SR3"),
    "S.ADDI": (0x2, "SI8S"),
    "S.LD": (0x3, "SR2"),
    "S.ST": (0x4, "SR2"),
    "S.BZ": (0x5, "SB8"),
    "S.BNZ": (0x6, "SB8"),
    "S.JR": (0x7, "SR1"),
    "S.JAL": (0x8, "SJ12"),
    "S.LDI": (0x9, "SI8U"),
    "S.RET": (0xF, "S0"),
}


# Extension P system registers: names accepted by MFSR/MTSR.
SYSTEM_REGS = {"STATUS": 0x00, "EPC": 0x01, "CAUSE": 0x02, "USP": 0x08, "UFP": 0x09, "UGP": 0x0A,
    # Extension V (doc/spec_CPU_vm.md)
    "VCTL": 0x40, "PTBR": 0x41, "VFAULT": 0x42, "TLBFLUSH": 0x43, "TLBINV": 0x44} | {
    f"RGN{n}_{field}": 0x10 + 4 * n + index
    for n in range(8)
    for index, field in enumerate(("START", "END", "FLAGS"))
}


def parse_system_reg(token: str, lineno: int) -> int:
    name = token.strip().upper()
    if name in SYSTEM_REGS:
        return SYSTEM_REGS[name]
    try:
        value = parse_number(token)
    except ValueError:
        raise ValueError(f"line {lineno}: unknown system register: {token}") from None
    if value not in SYSTEM_REGS.values():
        raise ValueError(f"line {lineno}: unknown system register number: {token}")
    return value


def strip_comment(line: str) -> str:
    return line.split(";", 1)[0].split("#", 1)[0].strip()


@functools.lru_cache(maxsize=1 << 16)
def _tokens(line: str) -> tuple[str, ...]:
    # Keep [..] and ".." as single tokens.
    return tuple(re.findall(r'\[.*?\]|".*?"|[^,\s]+', line))


def tokenize(line: str) -> list[str]:
    # Every pass tokenizes every line, and compiler output repeats lines a lot.
    return list(_tokens(line))


def parse_number(text: str) -> int:
    t = text.strip().replace("_", "")
    sign = 1
    if t.startswith("+"):
        t = t[1:]
    elif t.startswith("-"):
        sign = -1
        t = t[1:]

    if t.startswith("0x"):
        return sign * int(t, 16)
    if t.startswith("0b"):
        return sign * int(t, 2)
    return sign * int(t, 10)


def parse_reg(token: str, lineno: int) -> int:
    key = token.upper()
    if key not in REGS:
        raise ValueError(f"line {lineno}: invalid register '{token}'")
    return REGS[key]


def parse_short_reg(token: str, lineno: int) -> int:
    reg = parse_reg(token, lineno)
    if reg <= 14:
        return reg
    if reg == 31:
        return 15
    raise ValueError(f"line {lineno}: short mode register must be R0..R14 or R31/LR, got '{token}'")


def parse_mem(token: str, lineno: int) -> tuple[str, str]:
    # Format: [R1], [R1+8], [R1-8], [R1 + label]
    m = re.fullmatch(r"\[(.+)\]", token.strip())
    if not m:
        raise ValueError(f"line {lineno}: invalid memory operand '{token}'")
    expr = m.group(1).strip()

    # Split base and optional +/- offset.
    mm = re.fullmatch(r"([A-Za-z0-9_]+)\s*([+-])?\s*(.*)", expr)
    if not mm:
        raise ValueError(f"line {lineno}: invalid memory operand '{token}'")

    base = mm.group(1)
    sign = mm.group(2)
    offs = mm.group(3).strip()

    if sign is None or offs == "":
        return base, "0"

    if sign == "-":
        return base, f"-{offs}"
    return base, offs


def check_i16(value: int, lineno: int, what: str = "immediate") -> int:
    if not -32768 <= value <= 32767:
        raise ValueError(f"line {lineno}: {what} out of i16 range: {value}")
    return value


def check_u32(value: int, lineno: int, what: str = "immediate") -> int:
    if not -0x8000_0000 <= value <= 0xFFFF_FFFF:
        raise ValueError(f"line {lineno}: {what} out of signed/u32 range: {value}")
    return value & 0xFFFF_FFFF


def check_i8(value: int, lineno: int, what: str = "immediate") -> int:
    if not -128 <= value <= 127:
        raise ValueError(f"line {lineno}: {what} out of i8 range: {value}")
    return value


def check_u8(value: int, lineno: int, what: str = "immediate") -> int:
    if not 0 <= value <= 0xFF:
        raise ValueError(f"line {lineno}: {what} out of u8 range: {value}")
    return value


def check_i12(value: int, lineno: int, what: str = "immediate") -> int:
    if not -2048 <= value <= 2047:
        raise ValueError(f"line {lineno}: {what} out of i12 range: {value}")
    return value


def be32(raw: int) -> bytes:
    return bytes([
        (raw >> 24) & 0xFF,
        (raw >> 16) & 0xFF,
        (raw >> 8) & 0xFF,
        raw & 0xFF,
    ])


def be16(raw: int) -> bytes:
    return bytes([
        (raw >> 8) & 0xFF,
        raw & 0xFF,
    ])


def enc_r(op: int, rd: int, rs1: int, rs2: int) -> bytes:
    raw = (op << 26) | (rd << 21) | (rs1 << 16) | (rs2 << 11)
    return be32(raw)


def enc_extr(op2: int, rd: int, rs1: int, rs2: int = 0, rs3: int = 0) -> bytes:
    return be32((0x39 << 26) | (op2 << 20) | (rd << 15) | (rs1 << 10) | (rs2 << 5) | rs3)


def enc_i(op: int, rd: int, rs1: int, imm16: int) -> bytes:
    raw = (op << 26) | (rd << 21) | (rs1 << 16) | (imm16 & 0xFFFF)
    return be32(raw)


def enc_m(op: int, rd: int, base: int, off16: int) -> bytes:
    raw = (op << 26) | (rd << 21) | (base << 16) | (off16 & 0xFFFF)
    return be32(raw)


def enc_imm32(op: int, rd: int, imm32: int) -> bytes:
    if op == 0x3D:
        imm16 = (imm32 >> 16) & 0xFFFF
    elif op == 0x3C:
        imm16 = imm32 & 0xFFFF
    else:
        raise ValueError(f"unsupported imm32 opcode: 0x{op:02X}")
    raw = (op << 26) | (rd << 21) | imm16
    return be32(raw)


def enc_s_r2(op: int, rd: int, rs1: int) -> bytes:
    raw = ((op & 0x0F) << 12) | ((rd & 0x0F) << 8) | ((rs1 & 0x0F) << 4)
    return be16(raw)


def enc_s_r3(op: int, rd: int, rs1: int, rs2: int) -> bytes:
    raw = ((op & 0x0F) << 12) | ((rd & 0x0F) << 8) | ((rs1 & 0x0F) << 4) | (rs2 & 0x0F)
    return be16(raw)


def enc_s_i8(op: int, rd: int, imm8: int) -> bytes:
    raw = ((op & 0x0F) << 12) | ((rd & 0x0F) << 8) | (imm8 & 0xFF)
    return be16(raw)


def enc_s_i12(op: int, imm12: int) -> bytes:
    raw = ((op & 0x0F) << 12) | (imm12 & 0x0FFF)
    return be16(raw)


@dataclass
class SourceLine:
    lineno: int
    text: str
    source: str = "<input>"


class Assembler:
    def __init__(self, strip: bool = False, sparse: bool = False, object_mode: bool = False) -> None:
        # A relocatable object instead of an image: see object_file().
        self.object_mode = object_mode
        self.data_start: int | None = None
        # (offset, type, extern name or None, local target, addend)
        self.relocations: list[tuple[int, int, str | None, int, int]] = []
        self.symbols: dict[str, int] = {}
        self.lines: list[SourceLine] = []
        self.output = bytearray()
        self.pc = 0
        # Address of output[0]. Stays 0 unless --strip omits leading padding.
        self.image_base = 0
        # Omit zero padding before the first emitted byte (for ROM images).
        # Gaps between emitted sections are still padded.
        self.strip = strip
        self.sparse = sparse
        self.blocks: list[tuple[int, bytes]] = []
        # R/W/X mask of each sparse block, set by .PERM (0 when never set).
        self.block_perms: list[int] = []
        # (stack_top, stack_size) from .PROTECTED; selects a PROTECTED .wax.
        self.protection: tuple[int, int] | None = None
        self._block_base = 0
        self._block_start = 0
        self._perm = 0
        self._block_perm = 0
        # Branch instructions recorded during pass1 for far-jump analysis.
        self.branch_records: list[dict] = []
        # Monotonic counter for generated trampoline labels.
        self.far_counter = 0

    def load(self, text: str) -> None:
        self.lines = [SourceLine(i + 1, line) for i, line in enumerate(text.splitlines())]

    def _read_text_file(self, path: str) -> str:
        with open(path, "r", encoding="utf-8") as f:
            return f.read()

    def _preprocess_text(self, text: str, source: str, base_dir: str) -> list[SourceLine]:
        macros: dict[str, tuple[list[str], list[str]]] = {}
        consts: dict[str, str] = {}
        include_stack: list[str] = []
        macro_stack: list[str] = []

        def apply_consts(line: str) -> str:
            out = line
            for name, value in consts.items():
                out = re.sub(rf"\b{re.escape(name)}\b", value, out)
            return out

        def preprocess_source(src_text: str, src_name: str, src_dir: str) -> list[SourceLine]:
            out: list[SourceLine] = []
            raw_lines = src_text.splitlines()
            i = 0

            while i < len(raw_lines):
                lineno = i + 1
                raw = raw_lines[i]
                stripped = strip_comment(raw)
                i += 1

                if self.object_mode and raw.strip() == DATA_MARK:
                    stripped = ".DATA"
                if not stripped:
                    continue

                tokens = tokenize(stripped)
                if not tokens:
                    continue

                op = tokens[0].upper()

                if op == ".INCLUDE":
                    if len(tokens) != 2:
                        raise ValueError(f"line {lineno}: .INCLUDE expects 1 operand")

                    path_token = tokens[1]
                    if path_token.startswith('"') and path_token.endswith('"'):
                        rel_path = path_token[1:-1]
                    else:
                        rel_path = path_token

                    include_path = rel_path
                    if not os.path.isabs(include_path):
                        include_path = os.path.join(src_dir, rel_path)
                    include_path = os.path.abspath(include_path)

                    if include_path in include_stack:
                        raise ValueError(
                            f"line {lineno}: cyclic .INCLUDE detected for '{include_path}'"
                        )

                    include_stack.append(include_path)
                    child_text = self._read_text_file(include_path)
                    child_dir = os.path.dirname(include_path)
                    out.extend(preprocess_source(child_text, include_path, child_dir))
                    include_stack.pop()
                    continue

                if op == ".DEFINE":
                    if len(tokens) < 2:
                        raise ValueError(f"line {lineno}: .DEFINE expects a macro name")
                    name = tokens[1]
                    if not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", name):
                        raise ValueError(f"line {lineno}: invalid macro name '{name}'")
                    if name in macros:
                        raise ValueError(f"line {lineno}: duplicate macro '{name}'")

                    params = tokens[2:]
                    seen_params: set[str] = set()
                    for param in params:
                        if not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", param):
                            raise ValueError(
                                f"line {lineno}: invalid macro parameter '{param}'"
                            )
                        if param in seen_params:
                            raise ValueError(
                                f"line {lineno}: duplicate macro parameter '{param}'"
                            )
                        seen_params.add(param)

                    body: list[str] = []
                    found_end = False
                    while i < len(raw_lines):
                        body_lineno = i + 1
                        body_raw = raw_lines[i]
                        body_stripped = strip_comment(body_raw)
                        i += 1

                        body_tokens = tokenize(body_stripped) if body_stripped else []
                        if body_tokens and body_tokens[0].upper() == ".ENDDEF":
                            if len(body_tokens) != 1:
                                raise ValueError(
                                    f"line {body_lineno}: .ENDDEF takes no operands"
                                )
                            found_end = True
                            break

                        body.append(body_raw)

                    if not found_end:
                        raise ValueError(
                            f"line {lineno}: missing .ENDDEF for macro '{name}'"
                        )

                    macros[name] = (params, body)
                    continue

                if op == ".CONST":
                    mconst = re.fullmatch(
                        r"\.CONST\s+([A-Za-z_][A-Za-z0-9_]*)\s+(.+)",
                        stripped,
                    )
                    if not mconst:
                        raise ValueError(
                            f"line {lineno}: .CONST expects '<name> <replacement>'"
                        )

                    name = mconst.group(1)
                    replacement = mconst.group(2).strip()
                    if name in consts:
                        raise ValueError(f"line {lineno}: duplicate constant '{name}'")
                    consts[name] = replacement
                    continue

                replaced = apply_consts(stripped)
                tokens = tokenize(replaced)
                if not tokens:
                    continue

                first = tokens[0]
                if first in macros:
                    params, body = macros[first]
                    args = tokens[1:]
                    if len(args) != len(params):
                        raise ValueError(
                            f"line {lineno}: macro '{first}' expects {len(params)} operands"
                        )

                    if first in macro_stack:
                        raise ValueError(
                            f"line {lineno}: recursive macro expansion detected for '{first}'"
                        )

                    repl = dict(zip(params, args))
                    macro_stack.append(first)
                    for macro_line in body:
                        expanded_line = macro_line
                        for param, arg in repl.items():
                            expanded_line = re.sub(
                                rf"\b{re.escape(param)}\b",
                                arg,
                                expanded_line,
                            )
                        out.extend(
                            preprocess_source(
                                expanded_line,
                                src_name,
                                src_dir,
                            )
                        )
                    macro_stack.pop()
                    continue

                if op == ".ENDDEF":
                    raise ValueError(f"line {lineno}: stray .ENDDEF")

                out.append(SourceLine(lineno, replaced, src_name))

            return out

        return preprocess_source(text, source, base_dir)

    def symbol_value(self, token: str) -> int | None:
        """The address a label or `label+N` / `label-N` operand refers to."""
        if token in self.symbols:
            return self.symbols[token]
        match = re.fullmatch(r"([A-Za-z_][A-Za-z0-9_]*)([+-][0-9]+)", token)
        if match and match[1] in self.symbols:
            return (self.symbols[match[1]] + int(match[2])) & 0xFFFF_FFFF
        return None

    def parse_imm_or_label(self, token: str, lineno: int) -> int:
        value = self.symbol_value(token)
        if value is not None:
            if self.object_mode:
                raise ValueError(f"line {lineno}: '{token}' cannot be relocated here")
            return value
        try:
            return parse_number(token)
        except Exception as exc:
            raise ValueError(f"line {lineno}: undefined symbol '{token}'") from exc

    def parse_jump_target(self, token: str, lineno: int) -> tuple[int, bool]:
        # Jump targets may be labels, absolute numeric addresses, or relative
        # numeric offsets prefixed with R!.
        if token.startswith("R!"):
            try:
                return parse_number(token[2:]), True
            except Exception as exc:
                raise ValueError(f"line {lineno}: invalid relative jump target '{token}'") from exc
        if self.object_mode:
            value = self.symbol_value(token)
            if value is None:
                raise ValueError(f"line {lineno}: undefined symbol '{token}'")
            return value, False
        return self.parse_imm_or_label(token, lineno), False

    def relocation(self, token: str) -> tuple[str | None, int, int] | None:
        """In object mode, (extern name, local target, addend) of an operand that
        names a label of this unit or a global symbol of another; else None."""
        if not self.object_mode:
            return None
        if token in self.symbols:
            return None, self.symbols[token], 0
        match = re.fullmatch(r"([A-Za-z_][A-Za-z0-9_]*)([+-][0-9]+)?", token)
        if not match:
            return None
        name, addend = match[1], int(match[2] or 0) & 0xFFFF_FFFF
        if name in self.symbols:
            return None, self.symbols[name], addend
        if name.startswith("_"):
            return name, 0, addend
        return None

    def add_relocation(self, kind: int, target: tuple[str | None, int, int]) -> None:
        self.relocations.append((len(self.output), kind, *target))

    def emit_word_value(self, token: str, lineno: int) -> None:
        """.DWORD."""
        target = self.relocation(token)
        if target is None:
            self.emit32(self.parse_imm_or_label(token, lineno))
        else:
            self.add_relocation(RELOC_WORD32, target)
            self.emit32(0)

    def set_pc(self, new_pc: int, lineno: int) -> None:
        if new_pc < 0:
            raise ValueError(f"line {lineno}: negative .ORG value")
        if new_pc < self.pc:
            raise ValueError(f"line {lineno}: .ORG overlaps existing output")
        if self.sparse:
            if new_pc > self.pc:
                self._close_block()
            if self._block_start == len(self.output):
                if not self.blocks:
                    self.image_base = new_pc
                self._block_base = new_pc
                self._block_perm = self._perm
            self.pc = new_pc
            return
        if self.strip and not self.output:
            self.image_base = new_pc
        else:
            while len(self.output) < new_pc - self.image_base:
                self.output.append(0)
        self.pc = new_pc

    def _close_block(self) -> None:
        if len(self.output) > self._block_start:
            self.blocks.append((self._block_base, bytes(self.output[self._block_start:])))
            self.block_perms.append(self._block_perm)
            self._block_start = len(self.output)

    def set_perm(self, text: str, lineno: int) -> None:
        """.PERM: bytes emitted from here on belong to a new block with this R/W/X mask."""
        mask = 0
        for letter in text.lower():
            bit = {"r": 1, "w": 2, "x": 4}.get(letter)
            if bit is None or mask & bit:
                raise ValueError(f"line {lineno}: .PERM expects letters from 'rwx'")
            mask |= bit
        self._perm = mask
        if self.sparse:
            self._close_block()
            if self._block_start == len(self.output):
                if not self.blocks:
                    self.image_base = self.pc
                self._block_base = self.pc
                self._block_perm = mask

    def set_protection(self, tokens: list[str], lineno: int) -> None:
        if len(tokens) != 3:
            raise ValueError(f"line {lineno}: .PROTECTED expects a stack top and a stack size")
        if self.protection is not None:
            raise ValueError(f"line {lineno}: .PROTECTED may only appear once")
        self.protection = (
            check_u32(self.parse_imm_or_label(tokens[1], lineno), lineno, "stack top"),
            check_u32(self.parse_imm_or_label(tokens[2], lineno), lineno, "stack size"),
        )

    def protected_blocks(self) -> list[tuple[int, bytes, int]]:
        """Blocks with their .PERM masks, for packing a PROTECTED .wax."""
        return [(address, data, perm) for (address, data), perm in zip(self.blocks, self.block_perms)]

    def _split_label(self, line: str) -> tuple[str | None, str]:
        if ":" not in line:
            return None, line
        label, rest = line.split(":", 1)
        label = label.strip()
        if not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", label):
            raise ValueError(f"invalid label '{label}'")
        return label, rest.strip()

    def _zero_count(self, tokens: list[str], lineno: int) -> int:
        if len(tokens) != 2:
            raise ValueError(f"line {lineno}: .ZERO expects 1 operand")
        count = parse_number(tokens[1])
        if not 0 <= count <= 0x1000000:
            raise ValueError(f"line {lineno}: .ZERO count out of range: {count}")
        return count

    def pass1(self) -> None:
        self.pc = 0
        self.symbols = {}
        self.branch_records = []
        self.data_start = None
        for entry_index, entry in enumerate(self.lines):
            line = strip_comment(entry.text)
            if not line:
                continue

            label, rest = self._split_label(line)
            if label is not None:
                if label in self.symbols:
                    raise ValueError(f"line {entry.lineno}: duplicate label '{label}'")
                self.symbols[label] = self.pc
                line = rest
                if not line:
                    continue

            tokens = tokenize(line)
            if not tokens:
                continue

            op = tokens[0].upper()
            if op == ".ORG" and not self.object_mode:
                if len(tokens) != 2:
                    raise ValueError(f"line {entry.lineno}: .ORG expects 1 operand")
                self.pc = parse_number(tokens[1])
                continue
            if self.object_mode and op in {".ORG", ".PERM", ".PROTECTED"}:
                raise ValueError(f"line {entry.lineno}: {op} is not allowed in an object")
            if self.object_mode and op == ".DATA":
                if self.data_start is not None:
                    raise ValueError(f"line {entry.lineno}: duplicate data section")
                self.pc = (self.pc + 3) & ~3
                self.data_start = self.pc
                continue
            if op in {".PERM", ".PROTECTED"}:
                continue
            if op == ".BYTE":
                self.pc += 1
                continue
            if op == ".WORD":
                self.pc += 2
                continue
            if op == ".DWORD":
                self.pc += 4
                continue
            if op == ".ZERO":
                self.pc += self._zero_count(tokens, entry.lineno)
                continue
            if op == ".DB":
                for item in tokens[1:]:
                    if item.startswith('"') and item.endswith('"'):
                        self.pc += len(item[1:-1].encode())
                    else:
                        self.pc += 1
                continue
            if op == ".STRING":
                text_part = line.split(".STRING", 1)[1].strip()
                if not (text_part.startswith('"') and text_part.endswith('"')):
                    raise ValueError(f"line {entry.lineno}: .STRING expects a quoted string")
                self.pc += len(text_part[1:-1].encode())
                continue

            if op not in OP_INFO:
                raise ValueError(f"line {entry.lineno}: unknown instruction '{op}'")
            _, kind = OP_INFO[op]
            if kind in {"B", "J"}:
                # Normal-mode branch: remember it for far-jump analysis.
                # Operand layout: B = op rs1 rs2 target; J = op target.
                target_token = tokens[3] if kind == "B" else tokens[1]
                if not target_token.startswith("R!"):
                    self.branch_records.append({
                        "index": entry_index,
                        "op": op,
                        "kind": kind,
                        "target": target_token,
                        "pc": self.pc,
                        "size": INSN_SIZE,
                    })
            if kind in {"SR2", "SR3", "SI8S", "SI8U", "SB8", "SJ12", "SR1", "S0"}:
                self.pc += SHORT_INSN_SIZE
            else:
                self.pc += INSN_SIZE

    def _find_far_branches(self) -> list[dict]:
        """Label-targeted branches whose relative offset exceeds the
        encoding range. Short-mode branches (S.BZ/S.BNZ/S.JAL) are emitted
        by the compiler only inside small short blocks, so they keep their
        existing range check and are never rewritten here."""
        far: list[dict] = []
        for rec in self.branch_records:
            target = rec["target"]
            if target in self.symbols:
                addr = self.symbols[target]
            else:
                try:
                    addr = parse_number(target)
                except ValueError:
                    # Where another unit's symbol ends up is not known yet.
                    if self.relocation(target) is not None:
                        far.append(rec)
                    continue
            offset = addr - (rec["pc"] + rec["size"])
            if not -32768 <= offset <= 32767:
                far.append(rec)
        return far

    def _rewrite_branch(self, text: str, tag: str) -> str:
        stripped = strip_comment(text)
        tokens = tokenize(stripped)
        tokens[-1] = tag
        indent = text[:len(text) - len(text.lstrip())]
        return indent + " ".join(tokens)

    def _insert_trampolines(self, far: list[dict]) -> None:
        """Rewrite each far branch to jump to a trampoline placed
        immediately after it. The trampoline loads the absolute target
        address into R14 and jumps through it. R14 is dead at every
        branch site because the compiler flushes its stack cache before
        emitting JMP/JAL/BEQ/BNE. Conditional branches get a skip JMP so
        the not-taken path falls through past the trampoline."""
        far_by_index = {rec["index"]: rec for rec in far}
        new_lines: list[SourceLine] = []
        for index, entry in enumerate(self.lines):
            rec = far_by_index.get(index)
            if rec is None:
                new_lines.append(entry)
                continue
            kind = rec["kind"]
            op = rec["op"]
            target = rec["target"]
            conditional = kind == "B"
            link = op == "JAL"
            self.far_counter += 1
            tag = f"__solc_far_tramp_{self.far_counter}"
            end_tag = f"{tag}_end"
            new_lines.append(SourceLine(
                entry.lineno, self._rewrite_branch(entry.text, tag), entry.source))
            if conditional:
                new_lines.append(SourceLine(entry.lineno, f"    JMP {end_tag}", entry.source))
            new_lines.append(SourceLine(entry.lineno, f"{tag}:", entry.source))
            if target in self.symbols or self.relocation(target) is not None:
                new_lines.append(SourceLine(entry.lineno, f"    LDIH R14, {target}", entry.source))
                new_lines.append(SourceLine(entry.lineno, f"    LDIL R14, {target}", entry.source))
            else:
                value = parse_number(target) & 0xFFFFFFFF
                new_lines.append(SourceLine(
                    entry.lineno, f"    LDIH R14, 0x{(value >> 16) & 0xFFFF:04X}", entry.source))
                new_lines.append(SourceLine(
                    entry.lineno, f"    LDIL R14, 0x{value & 0xFFFF:04X}", entry.source))
            new_lines.append(SourceLine(
                entry.lineno, f"    {'JALR' if link else 'JR'} R14", entry.source))
            if conditional:
                new_lines.append(SourceLine(entry.lineno, f"{end_tag}:", entry.source))
        self.lines = new_lines

    def emit8(self, value: int) -> None:
        self.output.append(value & 0xFF)
        self.pc += 1

    def emit16(self, value: int) -> None:
        self.output += struct.pack(">H", value & 0xFFFF)
        self.pc += 2

    def emit32(self, value: int) -> None:
        self.output += struct.pack(">I", value & 0xFFFF_FFFF)
        self.pc += 4

    def emit_insn(self, data: bytes) -> None:
        if len(data) not in {SHORT_INSN_SIZE, INSN_SIZE}:
            raise ValueError("internal error: instruction must be 2 or 4 bytes")
        self.output += data
        self.pc += len(data)

    def branch_offset(self, target_token: str, lineno: int, insn_size: int) -> int:
        target, is_relative = self.parse_jump_target(target_token, lineno)
        if is_relative:
            return target
        return target - (self.pc + insn_size)

    def pass2(self) -> None:
        self.pc = 0
        self.output = bytearray()
        self.blocks = []
        self.block_perms = []
        self.protection = None
        self._block_base = 0
        self._block_start = 0
        self._perm = 0
        self._block_perm = 0
        self.image_base = 0
        self.relocations = []

        for entry in self.lines:
            line = strip_comment(entry.text)
            if not line:
                continue

            _, rest = self._split_label(line)
            line = rest if rest or ":" in line else line
            if not line:
                continue

            tokens = tokenize(line)
            if not tokens:
                continue

            op = tokens[0].upper()

            if self.object_mode and op == ".DATA":
                self.output += bytes(-len(self.output) & 3)
                self.pc = len(self.output)
                continue
            if op == ".ORG":
                self.set_pc(parse_number(tokens[1]), entry.lineno)
                continue
            if op == ".PERM":
                if len(tokens) != 2:
                    raise ValueError(f"line {entry.lineno}: .PERM expects 1 operand")
                self.set_perm(tokens[1], entry.lineno)
                continue
            if op == ".PROTECTED":
                self.set_protection(tokens, entry.lineno)
                continue
            if op == ".BYTE":
                self.emit8(self.parse_imm_or_label(tokens[1], entry.lineno))
                continue
            if op == ".WORD":
                self.emit16(self.parse_imm_or_label(tokens[1], entry.lineno))
                continue
            if op == ".DWORD":
                self.emit_word_value(tokens[1], entry.lineno)
                continue
            if op == ".ZERO":
                count = self._zero_count(tokens, entry.lineno)
                self.output += bytes(count)
                self.pc += count
                continue
            if op == ".DB":
                for item in tokens[1:]:
                    if item.startswith('"') and item.endswith('"'):
                        for b in item[1:-1].encode():
                            self.emit8(b)
                    else:
                        self.emit8(self.parse_imm_or_label(item, entry.lineno))
                continue
            if op == ".STRING":
                text_part = line.split(".STRING", 1)[1].strip()
                text = text_part[1:-1]
                for b in text.encode():
                    self.emit8(b)
                continue

            opcode, kind = OP_INFO[op]

            if kind == "R0":
                self.emit_insn(enc_r(opcode, 0, 0, 0))
                continue

            if kind == "WAIT":
                self.emit_insn(be32((opcode << 26) | 1))
                continue

            if kind == "R1":
                if len(tokens) != 2:
                    raise ValueError(f"line {entry.lineno}: {op} expects 1 operand")
                rd = parse_reg(tokens[1], entry.lineno)
                self.emit_insn(enc_r(opcode, rd, 0, 0))
                continue

            if kind == "DIS":
                if len(tokens) != 2:
                    raise ValueError(f"line {entry.lineno}: DIS expects 1 operand")
                count = self.parse_imm_or_label(tokens[1], entry.lineno)
                if not -0x8000 <= count <= 0x7FFF:
                    raise ValueError(f"line {entry.lineno}: immediate out of 16-bit range: {count}")
                self.emit_insn(enc_i(opcode, 0, 0, count))
                continue

            if kind == "SYS":
                # SYSCALL number[, context]: imm16 = context << 8 | number.
                if len(tokens) not in {2, 3}:
                    raise ValueError(f"line {entry.lineno}: SYSCALL expects 1 or 2 operands")
                number = check_u8(self.parse_imm_or_label(tokens[1], entry.lineno), entry.lineno, "syscall number")
                context = 0
                if len(tokens) == 3:
                    context = check_u8(self.parse_imm_or_label(tokens[2], entry.lineno), entry.lineno, "syscall context")
                self.emit_insn(enc_i(opcode, 0, 0, (context << 8) | number))
                continue

            if kind == "MFSR":
                if len(tokens) != 3:
                    raise ValueError(f"line {entry.lineno}: MFSR expects 2 operands")
                rd = parse_reg(tokens[1], entry.lineno)
                self.emit_insn(enc_i(opcode, rd, 0, parse_system_reg(tokens[2], entry.lineno)))
                continue

            if kind == "MTSR":
                if len(tokens) != 3:
                    raise ValueError(f"line {entry.lineno}: MTSR expects 2 operands")
                sr = parse_system_reg(tokens[1], entry.lineno)
                rs = parse_reg(tokens[2], entry.lineno)
                self.emit_insn(enc_i(opcode, 0, rs, sr))
                continue

            if kind == "R":
                if len(tokens) != 4:
                    raise ValueError(f"line {entry.lineno}: {op} expects 3 operands")
                rd = parse_reg(tokens[1], entry.lineno)
                rs1 = parse_reg(tokens[2], entry.lineno)
                rs2 = parse_reg(tokens[3], entry.lineno)
                self.emit_insn(enc_r(opcode, rd, rs1, rs2))
                continue

            if kind in {"F2", "F3", "F4"}:
                count = int(kind[1])
                if len(tokens) != count + 1:
                    raise ValueError(f"line {entry.lineno}: {op} expects {count} operands")
                registers = [parse_reg(token, entry.lineno) for token in tokens[1:]]
                self.emit_insn(enc_extr(opcode, *registers))
                continue

            if kind in {"A0", "A3", "A4"}:
                count = int(kind[1])
                if len(tokens) != count + 1:
                    raise ValueError(f"line {entry.lineno}: {op} expects {count} operands")
                registers = tokens[1:]
                if count:
                    address = registers[1]
                    if not (address.startswith("[") and address.endswith("]")):
                        raise ValueError(f"line {entry.lineno}: {op} expects [register] as operand 2")
                    registers[1] = address[1:-1].strip()
                registers = [parse_reg(token, entry.lineno) for token in registers]
                self.emit_insn(enc_extr(opcode, *(registers or [0, 0])))
                continue

            if kind == "I2":
                if len(tokens) != 3:
                    raise ValueError(f"line {entry.lineno}: {op} expects 2 operands")
                rd = parse_reg(tokens[1], entry.lineno)
                target = self.relocation(tokens[2])
                if target is not None and op in {"LDIH", "LDIL"}:
                    self.add_relocation(RELOC_HI16 if op == "LDIH" else RELOC_LO16, target)
                    self.emit_insn(enc_i(opcode, rd, 0, 0))
                    continue
                imm = self.parse_imm_or_label(tokens[2], entry.lineno)
                if op in {"LDIH", "LDIL"}:
                    if self.symbol_value(tokens[2]) is not None:
                        imm = (imm >> 16) & 0xFFFF if op == "LDIH" else imm & 0xFFFF
                    if not -0x8000 <= imm <= 0xFFFF:
                        raise ValueError(f"line {entry.lineno}: immediate out of 16-bit range: {imm}")
                    self.emit_insn(enc_i(opcode, rd, 0, imm))
                else:
                    imm = check_u32(imm, entry.lineno)
                    self.emit_insn(enc_imm32(opcode, rd, imm))
                continue

            if kind == "I":
                if len(tokens) != 4:
                    raise ValueError(f"line {entry.lineno}: {op} expects 3 operands")
                rd = parse_reg(tokens[1], entry.lineno)
                rs1 = parse_reg(tokens[2], entry.lineno)
                imm = self.parse_imm_or_label(tokens[3], entry.lineno)
                imm = check_i16(imm, entry.lineno)
                self.emit_insn(enc_i(opcode, rd, rs1, imm))
                continue

            if kind == "M":
                if len(tokens) != 3:
                    raise ValueError(f"line {entry.lineno}: {op} expects 2 operands")
                if op in {"ST", "STB", "STH"} and tokens[1].startswith("["):
                    mem_token = tokens[1]
                    rd_token = tokens[2]
                elif op in {"ST", "STB", "STH"}:
                    rd_token = tokens[1]
                    mem_token = tokens[2]
                else:
                    rd_token = tokens[1]
                    mem_token = tokens[2]

                rd = parse_reg(rd_token, entry.lineno)
                base_token, off_token = parse_mem(mem_token, entry.lineno)
                base = parse_reg(base_token, entry.lineno)
                off = self.parse_imm_or_label(off_token, entry.lineno)
                off = check_i16(off, entry.lineno, "offset")
                self.emit_insn(enc_m(opcode, rd, base, off))
                continue

            if kind == "B":
                if len(tokens) != 4:
                    raise ValueError(f"line {entry.lineno}: {op} expects 3 operands")
                rs1 = parse_reg(tokens[1], entry.lineno)
                rs2 = parse_reg(tokens[2], entry.lineno)
                off = self.branch_offset(tokens[3], entry.lineno, INSN_SIZE)
                off = check_i16(off, entry.lineno, "branch offset")
                # Immediate mode reuses rd field as rs2.
                self.emit_insn(enc_i(opcode, rs2, rs1, off))
                continue

            if kind == "J":
                if len(tokens) != 2:
                    raise ValueError(f"line {entry.lineno}: {op} expects 1 operand")
                off = self.branch_offset(tokens[1], entry.lineno, INSN_SIZE)
                off = check_i16(off, entry.lineno, "jump offset")
                self.emit_insn(enc_i(opcode, 0, 0, off))
                continue

            if kind == "SR2":
                if len(tokens) != 3:
                    raise ValueError(f"line {entry.lineno}: {op} expects 2 operands")
                rd = parse_short_reg(tokens[1], entry.lineno)
                rs1 = parse_short_reg(tokens[2], entry.lineno)
                self.emit_insn(enc_s_r2(opcode, rd, rs1))
                continue

            if kind == "SR3":
                if len(tokens) != 4:
                    raise ValueError(f"line {entry.lineno}: {op} expects 3 operands")
                rd = parse_short_reg(tokens[1], entry.lineno)
                rs1 = parse_short_reg(tokens[2], entry.lineno)
                rs2 = parse_short_reg(tokens[3], entry.lineno)
                self.emit_insn(enc_s_r3(opcode, rd, rs1, rs2))
                continue

            if kind == "SR1":
                if len(tokens) != 2:
                    raise ValueError(f"line {entry.lineno}: {op} expects 1 operand")
                rd = parse_short_reg(tokens[1], entry.lineno)
                self.emit_insn(enc_s_r2(opcode, rd, 0))
                continue

            if kind == "SI8S":
                if len(tokens) != 3:
                    raise ValueError(f"line {entry.lineno}: {op} expects 2 operands")
                rd = parse_short_reg(tokens[1], entry.lineno)
                imm = self.parse_imm_or_label(tokens[2], entry.lineno)
                imm = check_i8(imm, entry.lineno)
                self.emit_insn(enc_s_i8(opcode, rd, imm))
                continue

            if kind == "SI8U":
                if len(tokens) != 3:
                    raise ValueError(f"line {entry.lineno}: {op} expects 2 operands")
                rd = parse_short_reg(tokens[1], entry.lineno)
                imm = self.parse_imm_or_label(tokens[2], entry.lineno)
                imm = check_u8(imm, entry.lineno)
                self.emit_insn(enc_s_i8(opcode, rd, imm))
                continue

            if kind == "SB8":
                if len(tokens) != 3:
                    raise ValueError(f"line {entry.lineno}: {op} expects 2 operands")
                rd = parse_short_reg(tokens[1], entry.lineno)
                off = self.branch_offset(tokens[2], entry.lineno, SHORT_INSN_SIZE)
                off = check_i8(off, entry.lineno, "branch offset")
                self.emit_insn(enc_s_i8(opcode, rd, off))
                continue

            if kind == "SJ12":
                if len(tokens) != 2:
                    raise ValueError(f"line {entry.lineno}: {op} expects 1 operand")
                off = self.branch_offset(tokens[1], entry.lineno, SHORT_INSN_SIZE)
                off = check_i12(off, entry.lineno, "jump offset")
                self.emit_insn(enc_s_i12(opcode, off))
                continue

            if kind == "S0":
                if len(tokens) != 1:
                    raise ValueError(f"line {entry.lineno}: {op} expects no operands")
                self.emit_insn(enc_s_i8(opcode, 0, 0))
                continue

            raise ValueError(f"line {entry.lineno}: unsupported instruction form for {op}")

    def object_file(self) -> bytes:
        """The relocatable object after assemble() in object mode (big-endian):

        "S32O", code size, data size, definition count, extern count, relocation
        count, name table size; code and data; definitions (name offset, offset
        from the code start); externs (name offset); relocations (offset, type |
        extern index + 1 << 8, local target, addend); NUL-terminated names.
        """
        image = bytes(self.output) + bytes(-len(self.output) & 3)
        code_size = len(image) if self.data_start is None else self.data_start
        names = bytearray()

        def name_offset(name: str) -> int:
            offset = len(names)
            names.extend(name.encode() + b"\0")
            return offset

        tables = bytearray()
        definitions = sorted(name for name in self.symbols
                             if name.startswith("_") and not name.startswith("__solc_far_tramp_"))
        for name in definitions:
            tables += struct.pack(">II", name_offset(name), self.symbols[name])
        externs: dict[str, int] = {}
        for _, _, name, _, _ in self.relocations:
            if name is not None and name not in externs:
                externs[name] = len(externs) + 1
                tables += struct.pack(">I", name_offset(name))
        for offset, kind, name, target, addend in self.relocations:
            index = 0 if name is None else externs[name]
            tables += struct.pack(">IIII", offset, kind | index << 8, target, addend)
        header = OBJECT_MAGIC + struct.pack(">IIIIII", code_size, len(image) - code_size, len(definitions),
                                            len(externs), len(self.relocations), len(names))
        return header + image + bytes(tables) + bytes(names)

    def assemble(self, text: str, source: str = "<input>", base_dir: str | None = None) -> bytes:
        self.symbols.clear()
        root_dir = base_dir or os.getcwd()
        self.lines = self._preprocess_text(text, source, root_dir)
        # Far branches are rewritten to nearby trampolines. Each pass can
        # push other branches out of range, so iterate to a fixed point.
        for _ in range(1 + len(self.lines)):
            self.pass1()
            far = self._find_far_branches()
            if not far:
                break
            self._insert_trampolines(far)
        else:
            raise ValueError("far-branch trampoline iteration did not converge")
        self.pass2()
        if self.sparse:
            self._close_block()
        return bytes(self.output)


def main() -> None:
    parser = argparse.ArgumentParser(description="SRC32 assembler")
    parser.add_argument("input", help="input assembly file")
    parser.add_argument("-o", "--output",
                        help="output path (.wax selects WAX, .o a relocatable object; others write raw bytes)")
    parser.add_argument("--strip", action="store_true",
                        help="omit zero padding before the first byte (for ROM images at a nonzero origin); interior gaps are still padded")
    parser.add_argument("--entry",
                        help="WAX entry label or absolute address (requires a .wax output; default: first assembled byte)")
    args = parser.parse_args()
    out = args.output or (args.input + ".bin")
    wax_output = os.path.splitext(out)[1].lower() == ".wax"
    object_output = os.path.splitext(out)[1].lower() == ".o"
    if args.entry is not None and not wax_output:
        parser.error("--entry requires an output path with the .wax extension")

    with open(args.input, "r", encoding="utf-8") as f:
        text = f.read()

    assembler = Assembler(strip=args.strip or wax_output, sparse=wax_output, object_mode=object_output)
    binary = assembler.assemble(
        text,
        source=os.path.abspath(args.input),
        base_dir=os.path.dirname(os.path.abspath(args.input)),
    )
    output_bytes = assembler.object_file() if object_output else binary
    if assembler.protection is not None and not wax_output:
        parser.error(".PROTECTED requires an output path with the .wax extension")
    if wax_output:
        base = assembler.image_base
        entry_address = base
        if args.entry is not None:
            entry_address = assembler.symbols.get(args.entry)
            if entry_address is None:
                entry_address = parse_number(args.entry)
        entry_offset = entry_address - base

        wax_dir = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "wax"))
        if wax_dir not in sys.path:
            sys.path.insert(0, wax_dir)
        from wax import pack as pack_wax

        if assembler.protection is not None:
            try:
                output_bytes = pack_wax(base, entry_offset, assembler.protected_blocks(),
                                        protection=assembler.protection)
            except ValueError as exc:
                parser.error(f"cannot pack PROTECTED WAX: {exc}")
        else:
            output_bytes = pack_wax(base, entry_offset, assembler.blocks)

    with open(out, "wb") as f:
        f.write(output_bytes)

    if object_output:
        return  # quiet: cc assembles objects on its way to a program
    if wax_output:
        print(
            f"Assembled {len(binary)} bytes into WAX ({len(output_bytes)} bytes) -> {out} "
            f"(base 0x{base:08X}, entry 0x{(base + entry_offset) & 0xFFFFFFFF:08X})"
        )
    else:
        suffix = f" (base 0x{assembler.image_base:08X})" if args.strip else ""
        print(f"Assembled {len(binary)} bytes -> {out}{suffix}")


if __name__ == "__main__":
    main()
