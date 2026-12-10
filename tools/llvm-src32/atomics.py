"""LLVM atomics -> SRC32 Extension a (doc/spec_CPU.md section 4.9).

`load atomic`/`store atomic` are LD/ST with the FENCEs of the table in §4.9.
`cmpxchg` and `atomicrmw` use CAS, ASWAP and AADD, which are sequentially
consistent by themselves, so they need no FENCE whatever their ordering.
8/16-bit operations and the read-modify-writes without an instruction are CAS
loops on the aligned word that holds the value (memory is big-endian: the byte
at word offset n is in bits 31-8n..24-8n).

Each function takes the backend's `_Function` as `f`. R1..R8, R12 and the
immediate scratch R9 are used, never R13..R27 (they hold SSA values).
"""
from __future__ import annotations

import re

import fp


def size_of(f, inst, ty):
    """Bytes of an atomic access: 1, 2 or 4, naturally aligned."""
    size = f.layout.size(ty)
    if size > 4:
        f.fail("atomic operations wider than 32 bits are unsupported (SRC32 has no 64-bit atomic instruction)")
    if size not in (1, 2, 4):
        f.fail("atomic operations need an 8, 16 or 32-bit value")
    align = re.search(r"\balign\s+(\d+)", str(inst))
    if align and int(align.group(1)) < size:
        f.fail("misaligned atomic operations are unsupported")
    return size


def _single_thread(inst):
    # Ordering only against interrupts of the same hardware thread: those are
    # taken between instructions, which execute in order, so no FENCE.
    return 'syncscope("singlethread")' in str(inst)


def fence(f, inst):
    # Every fence ordering is acquire or stronger.
    if not _single_thread(inst):
        f.c.emit("FENCE")


def load_store(f, inst, op, value, base):
    """`load atomic` / `store atomic`; `base` is the register with the address."""
    size = size_of(f, inst, value.type)
    text = str(inst)
    ordering = re.search(r"\b(unordered|monotonic|acquire|release|seq_cst)\b(?=, align)", text)
    if not ordering:
        f.fail("unsupported atomic ordering")
    ordering = "" if _single_thread(inst) else ordering.group(1)
    if ordering == "seq_cst" or (op == "store" and ordering == "release"):
        f.c.emit("FENCE")
    f.scalar_memory(op, value, base, size * 8)
    if ordering == "seq_cst" or (op == "load" and ordering == "acquire"):
        f.c.emit("FENCE")


def _locate(f, pointer, size):
    """R4 = the aligned word of `pointer`, R5 = the bit position of the value
    in it, R12 = its mask."""
    c = f.c
    f.load(pointer, 1)
    c.imm(9, -4)
    c.emit("AND R4, R1, R9")
    c.imm(9, 3)
    c.emit("AND R5, R1, R9")
    c.imm(9, 4 - size)
    c.emit("XOR R5, R5, R9")
    c.imm(9, 3)
    c.emit("SLL R5, R5, R9")
    c.imm(12, (1 << 8 * size) - 1)
    c.emit("SLL R12, R12, R5")


def _extract(f, dst, word, size):
    """dst = the value at position R5 of register `word`, zero-extended."""
    f.c.emit(f"SRL R{dst}, R{word}, R5")
    f.narrow(dst, size * 8)


def _merge(f, dst, word, value):
    """dst = `word` with the field of mask R12 replaced by register `value`."""
    c = f.c
    c.emit(f"SLL R{dst}, R{value}, R5")
    c.emit(f"AND R{dst}, R{dst}, R12")
    c.imm(9, -1)
    c.emit("XOR R9, R9, R12")
    c.emit(f"AND R9, R{word}, R9")
    c.emit(f"OR R{dst}, R{dst}, R9")


def cmpxchg(f, inst, args):
    c = f.c
    pointer, expected, new = args
    size = size_of(f, inst, expected.type)
    done = c.fresh("cmpxchg_done")
    if size == 4:
        base = f.operand(pointer, 4)
        want = f.operand(expected, 6)
        c.emit(f"CAS R3, [R{base}], R{want}, R{f.operand(new, 7)}")
        c.move(1, 3)
        c.emit("ADDI R8, R0, 1")
        c.emit(f"BEQ R3, R{want}, {done}")
        c.move(8, 0)
        c.label(done)
    else:
        # The rest of the word may change under us: retry as long as the field
        # still matches. The FENCEs order a failure that did not reach a CAS.
        _locate(f, pointer, size)
        f.load(expected, 6)
        f.narrow(6, size * 8)
        f.load(new, 7)
        retry, failed = c.fresh("cmpxchg_retry"), c.fresh("cmpxchg_failed")
        c.emit("FENCE")
        c.mem("LD", 2, 4)
        c.label(retry)
        _extract(f, 1, 2, size)
        c.emit(f"BNE R1, R6, {failed}")
        _merge(f, 8, 2, 7)
        c.emit("CAS R3, [R4], R2, R8")
        swapped = c.fresh("cmpxchg_swapped")
        c.emit(f"BEQ R3, R2, {swapped}")
        c.move(2, 3)
        c.emit(f"JMP {retry}")
        c.label(swapped)
        c.emit("ADDI R8, R0, 1")
        c.emit(f"JMP {done}")
        c.label(failed)
        c.emit("FENCE")
        c.move(8, 0)
        c.label(done)
    slot = f.slots[inst]
    c.mem({1: "STB", 2: "STH", 4: "ST"}[size], 1, 29, slot)
    c.mem("STB", 8, 29, slot + f.layout.offset(inst.type, 1))


def operation(inst):
    match = re.search(r"\batomicrmw\s+(?:volatile\s+)?(\w+)", str(inst))
    return match.group(1) if match else ""


_BITWISE = {"add": "ADD", "sub": "SUB", "and": "AND", "or": "OR", "xor": "XOR"}


def _combine(f, op, size):
    """R8 = the new value from the old one in R7 and the operand in R6."""
    c, bits = f.c, size * 8
    skip = c.fresh("rmw_keep")
    if op == "xchg":
        c.move(8, 6)
    elif op in _BITWISE:
        c.emit(f"{_BITWISE[op]} R8, R7, R6")
    elif op == "nand":
        c.emit("AND R8, R7, R6")
        c.imm(9, -1)
        c.emit("XOR R8, R8, R9")
    elif op in ("max", "min", "umax", "umin"):
        if not op.startswith("u"):
            f.signed(7, bits)  # R6 was sign-extended before the loop
        compare = "SLTU" if op.startswith("u") else "SLT"
        c.move(8, 6)
        c.emit(f"{compare} R1, " + ("R6, R7" if op.endswith("max") else "R7, R6"))
        c.emit(f"BEQ R1, R0, {skip}")
        c.move(8, 7)
        c.label(skip)
    elif op == "uinc_wrap":  # old >= operand ? 0 : old + 1
        c.move(8, 0)
        c.emit("SLTU R1, R7, R6")
        c.emit(f"BEQ R1, R0, {skip}")
        c.emit("ADDI R8, R7, 1")
        c.label(skip)
    elif op == "udec_wrap":  # old == 0 || old > operand ? operand : old - 1
        c.move(8, 6)
        c.emit(f"BEQ R7, R0, {skip}")
        c.emit("SLTU R1, R6, R7")
        c.emit(f"BNE R1, R0, {skip}")
        c.emit("ADDI R8, R7, -1")
        c.label(skip)
    elif op in ("usub_cond", "usub_sat"):  # old >= operand ? old - operand : old or 0
        c.move(8, 7 if op == "usub_cond" else 0)
        c.emit("SLTU R1, R7, R6")
        c.emit(f"BNE R1, R0, {skip}")
        c.emit("SUB R8, R7, R6")
        c.label(skip)
    else:
        f.fail(f"unsupported atomicrmw operation {op}")


def atomicrmw(f, inst, args):
    c = f.c
    pointer, value = args
    op = operation(inst)
    size = size_of(f, inst, value.type)
    if op in ("fadd", "fsub", "fmin", "fmax"):
        _float_rmw(f, inst, op, pointer, value)
        return
    if size == 4 and op in ("xchg", "add", "sub"):
        base = f.operand(pointer, 3)
        operand = f.operand(value, 1)
        if op == "sub":
            c.emit(f"SUB R2, R0, R{operand}")
            operand = 2
        target = f.destination(inst)
        mnemonic = "ASWAP" if op == "xchg" else "AADD"
        c.emit(f"{mnemonic} R{target}, [R{base}], R{operand}")
        f.finish(inst, target)
        return
    if size == 4:
        f.load(pointer, 4)
    else:
        _locate(f, pointer, size)
    f.load(value, 6)
    if op in ("max", "min"):
        f.signed(6, size * 8)
    else:
        f.narrow(6, size * 8)
    retry, done = c.fresh("rmw_retry"), c.fresh("rmw_done")
    c.mem("LD", 2, 4)  # a first guess; the CAS that succeeds orders the access
    c.label(retry)
    if size == 4:
        c.move(7, 2)
        _combine(f, op, size)
    else:
        _extract(f, 7, 2, size)
        _combine(f, op, size)
        _merge(f, 8, 2, 8)
    c.emit("CAS R3, [R4], R2, R8")
    c.emit(f"BEQ R3, R2, {done}")
    c.move(2, 3)
    c.emit(f"JMP {retry}")
    c.label(done)
    if size == 4:
        c.move(1, 3)
    else:
        _extract(f, 1, 3, size)
    f.store(inst)


def _float_rmw(f, inst, op, pointer, value):
    """fadd/fsub/fmin/fmax on a float. Without the FPU, fadd and fsub call the
    runtime inside the loop, so the loop state lives below SP: [0] address,
    [4] operand, [8] the old word."""
    c = f.c
    if fp.kind(value.type) != "sf":
        f.fail(f"atomicrmw {op} is supported on float only")
    if not f.owner.fpu and op in ("fmin", "fmax"):
        f.fail(f"atomicrmw {op} needs the FPU")
    c.add_const(28, 28, -16)
    f.load(pointer, 1)
    c.mem("ST", 1, 28, 0)
    c.mem("LD", 1, 1)
    c.mem("ST", 1, 28, 8)
    f.load(value, 1)
    c.mem("ST", 1, 28, 4)
    retry, done = c.fresh("rmw_retry"), c.fresh("rmw_done")
    c.label(retry)
    if f.owner.fpu:
        c.mem("LD", 2, 28, 8)
        c.mem("LD", 1, 28, 4)
        c.emit(f"{op.upper()} R8, R2, R1")
    else:
        # runtime_call lowers SP by 8 before it asks for the arguments.
        def saved(offset_in_state):
            def emit(offset):
                c.mem("LD", 1, 28, 8 + offset_in_state)
                c.mem("ST", 1, 28, offset)
            return (4, emit)
        f.runtime_call(fp.instruction_routines(inst)[0], [saved(8), saved(4)])
        c.move(8, 1)
    c.mem("LD", 4, 28, 0)
    c.mem("LD", 2, 28, 8)
    c.emit("CAS R3, [R4], R2, R8")
    c.emit(f"BEQ R3, R2, {done}")
    c.mem("ST", 3, 28, 8)
    c.emit(f"JMP {retry}")
    c.label(done)
    c.add_const(28, 28, 16)
    c.move(1, 3)
    f.store(inst)
