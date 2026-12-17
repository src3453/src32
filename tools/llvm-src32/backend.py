"""Correctness-first, freestanding LLVM integer lowering for the SRC32 ISA.

SSA values live in frame slots, except that scalar values of at most 32 bits
are assigned to R13..R27 by a linear scan when they fit (see
`_Function.allocate_registers`).  Only the private stack ABI described here is
used: caller arguments are successive big-endian words at SP, FP points at the
saved FP/LR pair, and scalar results are returned in R1 (low), R2 (high).
WAX v4 call ABI 2 (abi2.py, doc/spec_WAX_v4.md §11) uses the same stack
layout with R30 = module DATA base, PC-relative code and function descriptors.
Between functions of one module R13..R27 are callee-saved: a function saves
the ones it uses in its frame and restores them before returning.
This is also the argument and result layout of WAX v3 call ABI 1
(doc/spec_WAX_v3.md §6), whose module rules (R30 = module origin, PIC,
import descriptors) the `pic` and `imports` options add.
"""
from __future__ import annotations

import contextlib
import re
from dataclasses import dataclass

from llvmlite import binding as llvm

import abi2
import atomics
import fp
import sched
from data import CompileError, DataImage, Layout, parse_type, split_top, symbol
from irview import ModuleView


# Extension P (doc/spec_CPU_priv.md) system register numbers accepted by
# cpt32_mfsr/cpt32_mtsr: STATUS, EPC, CAUSE, USP, UFP, UGP, RGN0..7 fields and
# the Extension V registers VCTL, PTBR, VFAULT, TLBFLUSH, TLBINV (doc/spec_CPU_vm.md).
_SYSTEM_REGISTERS = {0x00, 0x01, 0x02, 0x08, 0x09, 0x0A, 0x40, 0x41, 0x42, 0x43, 0x44} | {
    0x10 + 4 * region + field for region in range(8) for field in range(3)}
# C-callable compiler intrinsics. Each is lowered inline; none may be defined.
_INTRINSICS = ("cpt32_halt", "cpt32_syscall", "cpt32_mfsr", "cpt32_mtsr",
               "cpt32_run_user", "cpt32_return_to_kernel", "cpt32_jump", "cpt32_ctx_resume",
               "cpt32_cpu_features")
# Intrinsics that execute supervisor-only instructions (HALT, MFSR, MTSR, IRET).
_SETJMP_NAMES = ("setjmp", "_setjmp", "__builtin_setjmp", "longjmp", "_longjmp", "siglongjmp")
_SUPERVISOR_INTRINSICS = ("cpt32_halt", "cpt32_mfsr", "cpt32_mtsr",
                          "cpt32_run_user", "cpt32_return_to_kernel", "cpt32_ctx_resume")
_KERNEL_CONTEXT = "__llvm_src32_kernel_context"
# WAX v4: a runtime library that wants the startup information (to run FINI
# when the program exits) defines or exports this; the startup code calls it.
_RUNTIME_START = "fnd_runtime_start"
# Trap frame passed to syscall_dispatch: word 0 = CAUSE, word n = Rn
# (word 28 is unused and reads 0). 128 bytes, plus 8 bytes for the argument.
_TRAP_FRAME = 128
# Context-switching trap stub (doc/spec_Foundation.md §3): defining
# kernel_trap installs every IRQ/exception vector. cpt32_ctx_frame words:
# 0 = CAUSE, n = Rn (28..30 = interrupted bank), 31 = R31, 32 = EPC, 33 = STATUS.
_CTX_CURRENT, _CTX_DEPTH = "cpt32_ctx_current", "cpt32_trap_depth"
_CTX_EPC, _CTX_STATUS = 128, 132
_CTX_RESTORE = "__llvm_src32_ctx_restore"
_STATUS_RESTORED = 0x1A  # PIE | PU | PSM; IE stays 0 until IRET
# Registers holding SSA values. Between functions of a module R13..R20 are
# caller-saved (for values that live across no call) and R21..R27
# callee-saved (a function saves those it uses). The public call ABI 1 makes
# R1..R27 caller-saved, so no value assigned here may be live across a call
# that leaves the module or this function's frame (_CONTEXT_CALLS,
# setjmp/longjmp, imported functions).
_SCRATCH_VALUE_REGISTERS = tuple(range(13, 21))
_SAVED_VALUE_REGISTERS = tuple(range(21, 28))
_CONTEXT_CALLS = ("cpt32_run_user", "cpt32_return_to_kernel", "cpt32_ctx_resume", "cpt32_jump")
# Position-independent code (WAX v3 call ABI 1): R30 holds the module origin.
_ORIGIN = 30
# PIC values are resolved at origin 0 and again at this origin; a value that
# moves by the same amount is an address and gets R30 added at run time.
_PIC_PROBE = 0x00100000


def _round(n, a=4):
    return (n + a - 1) // a * a


def _instruction_tail(inst):
    text = str(inst).strip()
    assignment = r'^%(?:"(?:[^"\\]|\\.)*"|[-a-zA-Z$._0-9]+)\s*=\s*'
    text = re.sub(assignment, "", text, count=1)
    return re.sub(r"^" + re.escape(inst.opcode) + r"\s*", "", text, count=1)


def _bits(ty):
    bits = getattr(ty, "_src32_bits", None)
    if bits is None:
        bits = ty._src32_bits = _type_bits(ty)
    return bits


def _type_bits(ty):
    if ty.is_pointer:
        return 32
    if ty.type_kind == llvm.TypeKind.integer:
        return ty.type_width
    # float and double travel as their bit patterns, like i32 and i64.
    return {"sf": 32, "df": 64}.get(fp.kind(ty), 0)


def _mask_identifiers(text):
    text = re.sub(r'"(?:[^"\\]|\\.)*"', '""', text)
    return re.sub(r'[@%](?:"(?:[^"\\]|\\.)*"|[-a-zA-Z$._0-9]+)', "_", text)

@dataclass
class _Fixup:
    line: int
    register: int
    expression: object


class _Code:
    def __init__(self, origin, pic=False, relocatable=False, dispatch_width=0):
        self.relocatable = relocatable  # call ABI 2: lengths settle in abi2.finish
        # Extension D: instructions wait in `region` until it is scheduled
        # (sched.py), so read `lines` and `pc` only through the properties.
        self.width = dispatch_width
        self.region, self.loaded = [], frozenset()
        self._lines = [f".ORG 0x{origin:08X}"]
        self._pc = origin
        self.labels = {}
        self.fixups = []
        self.serial = 0
        self.pic = pic

    @property
    def lines(self):
        self.flush()
        return self._lines

    @property
    def pc(self):
        self.flush()
        return self._pc

    def emit(self, text):
        if not self.width:
            self._append(text)
            return
        self._queue(sched.decode(text))

    def _queue(self, node):
        self.region.append(node)
        if node.last or node.barrier:
            self.flush()

    def _append(self, line):
        if isinstance(line, abi2.Pseudo):
            self._lines.append(line)
            self._pc += 4 * line.size
        else:
            self._lines.append("    " + line)
            self._pc += 4
        if self._pc > 0xFFFFFFFF:
            raise CompileError("generated code exceeds the 32-bit address space")

    def flush(self):
        if not self.region:
            return
        region, self.region = self.region, []
        cycles, self.loaded = sched.schedule(region, self.width, self.loaded)
        for cycle in cycles:
            if len(cycle) > 1:
                self._append(f"DIS {len(cycle)}")
            for node in cycle:
                if node.fixup is not None:
                    node.fixup.line = len(self._lines)
                self._append(node.line)

    @contextlib.contextmanager
    def unscheduled(self):
        """Keeps the instructions emitted inside exactly as written."""
        self.flush()
        width, self.width = self.width, 0
        try:
            yield
        finally:
            self.width = width

    def label(self, name):
        if name in self.labels:
            raise CompileError(f"duplicate generated label {name}")
        self.labels[name] = self.pc
        self._lines.append(name + ":")

    def fresh(self, hint="local"):
        self.serial += 1
        return f"__llvm_src32_{hint}_{self.serial}"

    def imm(self, reg, value):
        if isinstance(value, int):
            value &= 0xFFFFFFFF
            signed = value - (1 << 32) if value & 0x80000000 else value
            if -32768 <= signed <= 32767:
                self.emit(f"ADDI R{reg}, R0, {signed}")
                return
            self.emit(f"LDIH R{reg}, 0x{value >> 16:04X}")
            self.emit(f"LDIL R{reg}, 0x{value & 65535:04X}")
        elif self.relocatable:
            self.pseudo("addr", reg, value)
        else:
            # Under PIC, resolve() makes the ADD an ADD R30 when the value is
            # an address, so the scheduler already treats it as reading R30.
            texts = [f"LDIH R{reg}, 0", f"LDIL R{reg}, 0"] + ([f"ADD R{reg}, R{reg}, R0"] if self.pic else [])
            fixup = _Fixup(None, reg, value)
            self.fixups.append(fixup)
            if not self.width:
                fixup.line = len(self._lines)
                for text in texts:
                    self._append(text)
                return
            nodes = [sched.decode(text) for text in texts]
            nodes[0].fixup = fixup
            for node in nodes[1:]:
                node.glued = True
            if self.pic:
                nodes[2].reads = nodes[2].reads | {_ORIGIN}
            self.region.extend(nodes)

    def pseudo(self, kind, register, expression):
        line = abi2.Pseudo(kind, register, expression, abi2.LONG[kind])
        if not self.width:
            self._append(line)
            return
        self._queue(sched.pseudo(line))

    def jump(self, label):
        if self.relocatable:
            self.pseudo("jump", None, label)
            return
        self.imm(12, ("label", label))
        self.emit("JR R12")

    def move(self, dst, src):
        if dst != src:
            self.emit(f"ADD R{dst}, R{src}, R0")

    def add_const(self, dst, src, value, scratch=11):
        if -32768 <= value <= 32767:
            self.emit(f"ADDI R{dst}, R{src}, {value}")
        else:
            self.imm(scratch, value)
            self.emit(f"ADD R{dst}, R{src}, R{scratch}")

    def mem(self, op, reg, base, offset=0):
        if not -32768 <= offset <= 32767:
            self.add_const(11, base, offset, scratch=10)
            base, offset = 11, 0
        self.emit(f"{op} R{reg}, [R{base}+{offset}]")

    def value(self, fix, image):
        kind, expression, *extra = fix.expression
        if kind == "label":
            if expression not in self.labels:
                raise CompileError(f"unresolved function or block {expression}")
            value = self.labels[expression]
        elif kind == "constant":
            value = image.resolve(expression)
            if extra:
                value >>= extra[0]
        elif kind == "image":
            value = getattr(image, expression)
        elif kind == "bytes":
            ty, text, offset = expression
            _, untyped = parse_type(text, image.module)
            data = image.constant(ty, untyped)
            value = int.from_bytes(data[offset:offset + 4].ljust(4, b"\0"), "big")
        else:
            raise CompileError(f"internal relocation kind {kind}")
        return value & 0xFFFFFFFF

    def resolve(self, image, moved=None):
        """Patch every fixup. For PIC, `moved` holds each value resolved with
        the image at _PIC_PROBE: an unchanged value is absolute, one moved by
        _PIC_PROBE is image-relative and gets R30 added."""
        for index, fix in enumerate(self.fixups):
            value = self.value(fix, image)
            self.lines[fix.line] = f"    LDIH R{fix.register}, 0x{value >> 16:04X}"
            self.lines[fix.line + 1] = f"    LDIL R{fix.register}, 0x{value & 65535:04X}"
            if not self.pic:
                continue
            delta = (moved[index] - value) & 0xFFFFFFFF
            if delta not in (0, _PIC_PROBE):
                raise CompileError(f"constant {fix.expression[1]} is not position independent")
            if delta:
                self.lines[fix.line + 2] = f"    ADD R{fix.register}, R{fix.register}, R{_ORIGIN}"


class _Function:
    def __init__(self, owner, function):
        self.owner, self.fn = owner, function
        self.c, self.layout = owner.code, owner.layout
        self.slots, self.objects, self.shadows = {}, {}, {}
        self.materialized = {}
        self.used = 0
        self.blocks = function.blocks
        self.block_index = {b: i for i, b in enumerate(self.blocks)}
        self.labels = {b: self.c.fresh("block") for b in self.blocks}
        self.epilogue = self.c.fresh("return")
        self.context = f"function @{function.name}"
        self.check_type(function.global_value_type.get_function_return(), allow_void=True)
        # A variadic callee finds its extra arguments right after the fixed ones:
        # va_start stores that address (call sites align each extra argument to
        # its own alignment, see call()).
        self.variadic = function.global_value_type.is_function_vararg
        header = str(function)
        attributes = " ".join(a.decode("utf-8") if isinstance(a, bytes) else str(a) for a in function.attributes)
        header += " " + attributes
        header = _mask_identifiers(header)
        if re.search(r"\b(?:(?!(?:ccc|fastcc)\b)[a-zA-Z_0-9]+cc|spir_func|spir_kernel|ptx_kernel|ptx_device|amdgpu_[a-z_]+|cc\s+\d+|naked)\b", header):
            self.fail("unsupported calling convention or naked function")
        # Clang's fastcc and inreg are source-target ABI hints; this whole-program
        # backend remaps both definitions and calls to the private SRC32 stack
        # ABI. Other conventions (and musttail's ABI guarantee) stay unsupported.
        if re.search(r"\b(?:inalloca|preallocated|byref|nest|swiftself|swifterror|swiftasync)\b", header):
            self.fail("unsupported ABI argument attribute")
        if re.search(r"\b(?:personality|prefix|prologue|comdat)\b", header):
            self.fail("unsupported function prefix, prologue, EH personality, or comdat")
        self.fixed_bytes = 0
        for arg in function.arguments:
            self.check_type(arg.type)
        for block in self.blocks:
            for inst in block.instructions:
                if not inst.is_void:
                    self.check_type(inst.type)
        self.regs = self.allocate_registers()
        # Callee-saved value registers this function uses, and their save slots.
        self.saved_registers = {register: self.allocate(4)
                                for register in sorted(set(self.regs.values()))
                                if register in _SAVED_VALUE_REGISTERS}
        for arg in function.arguments:
            if arg not in self.regs:
                self.slots[arg] = self.allocate(self.storage(arg.type))
            self.fixed_bytes += self.storage(arg.type)
        # The caller's R30 across calls that may change it: imported functions
        # (call ABI 1), and under call ABI 2 also every indirect call.
        self.saved_origin = self.allocate(4) if owner.imports or owner.abi2 else None
        definition = str(function).split("\n")
        definition = next((line for line in definition if line.startswith("define ")), "")
        self.signed_return = owner.abi2 and re.search(r"\bsignext\b", definition.split("@", 1)[0]) is not None
        for block in self.blocks:
            for inst in block.instructions:
                if not inst.is_void and inst not in self.regs:
                    self.slots[inst] = self.allocate(self.storage(inst.type))
                if inst.opcode == "phi":
                    self.shadows[inst] = self.allocate(self.storage(inst.type))
                if inst.opcode == "extractvalue":
                    aggregate = list(inst.operands)[0]
                    if aggregate not in self.slots:
                        self.materialized[inst] = self.allocate(self.storage(aggregate.type))
                if inst.opcode == "alloca":
                    ty, _ = parse_type(_instruction_tail(inst), owner.module)
                    self.check_type(ty)
                    if re.search(r"\b(?:inalloca|swifterror)\b", str(inst)):
                        self.fail("inalloca and swifterror allocations are unsupported")
                    align = self.alignment(inst, self.layout.align(ty))
                    count = list(inst.operands)[0]
                    if block == self.blocks[0] and count.is_constant and count.value_kind == llvm.ValueKind.constant_int:
                        n = count.get_constant_value()
                        self.objects[inst] = self.allocate(self.layout.size(ty) * n, align)
        self.frame_size = _round(self.used, 8)
        if self.frame_size > 0x7FFFFFF0:
            self.fail("function frame exceeds the supported 2 GiB range")

    def fail(self, message):
        raise CompileError(f"{self.context}: {message}")

    def leaves_frame(self, inst):
        """A call after which R13..R27 need not hold what they held before:
        an imported function (call ABI 1 makes them caller-saved), setjmp or
        longjmp (a longjmp resumes without the callees' restores), or an
        intrinsic that switches to another context."""
        if inst.opcode != "call":
            return False
        target = list(inst.operands)[-1]
        if target.value_kind != llvm.ValueKind.function:
            # A descriptor may lead into another module (call ABI 2).
            return self.owner.abi2 and target.value_kind != llvm.ValueKind.inline_asm
        name = target.name
        return (name in _SETJMP_NAMES or name in _CONTEXT_CALLS
                or self.owner.imports.get(name) == "function")

    def calls_out(self, inst):
        """Whether the lowering of `inst` jumps to other code (JALR), which may
        use the caller-saved value registers: a call that is not an inline
        intrinsic, or floating point done by runtime routines."""
        if self.owner.fpu and fp.native(inst):
            return False
        if inst.opcode == "atomicrmw":
            return atomics.operation(inst) in ("fadd", "fsub")
        if inst.opcode in ("fadd", "fsub", "fmul", "fdiv", "frem", "fcmp", "fpext", "fptrunc",
                           "fptosi", "fptoui", "sitofp", "uitofp"):
            return True
        if inst.opcode != "call":
            return False
        target = list(inst.operands)[-1]
        name = target.name if target.value_kind == llvm.ValueKind.function else ""
        if name in _INTRINSICS and name not in _CONTEXT_CALLS:
            return False
        if name in _SETJMP_NAMES and name not in self.owner.definitions:
            return False
        if name.startswith("llvm."):
            types = [inst.type] + [value.type for value in list(inst.operands)[:-1]]
            return any(fp.kind(ty) for ty in types if not ty.is_pointer)
        return True

    def allocate_registers(self):
        """Assign R13..R27 to scalar SSA values by linear scan.

        Each value gets the hull of its live range in block order: its
        definition (a phi is written by the edge copies at the end of each
        predecessor), its uses (a phi operand is read at the end of that
        predecessor) and every block boundary where it is live. Hulls that
        touch, even at one position, interfere. A value whose hull strictly
        contains a call that leaves the frame (leaves_frame) stays in memory;
        so does the value with the furthest end when the registers run out.
        """
        position, start, end = {}, {}, {}
        p = 0
        for block in self.blocks:
            start[block] = p
            for inst in block.instructions:
                position[inst] = p
                p += 2
            end[block] = p - 2

        def scalar(ty):
            return 0 < _bits(ty) <= 32

        arguments = {arg for arg in self.fn.arguments if scalar(arg.type)}
        values = [arg for arg in self.fn.arguments if arg in arguments]
        values += [inst for block in self.blocks for inst in block.instructions
                   if not inst.is_void and scalar(inst.type)]
        candidates = set(values)
        if not candidates:
            return {}

        successors, phi_defs, phi_uses = {}, {}, {}
        upward, defined = {}, {}
        lo, hi = {}, {}

        def touch(value, at):
            lo[value] = min(lo.get(value, at), at)
            hi[value] = max(hi.get(value, at), at)

        for arg in self.fn.arguments:
            if arg in candidates:
                touch(arg, -1)
        clobbers, calls, inner_calls = [], [], set()
        for block in self.blocks:
            instructions = list(block.instructions)
            successors[block] = [op for op in instructions[-1].operands
                                 if op.value_kind == llvm.ValueKind.basic_block]
            phi_defs[block] = {i for i in instructions if i.opcode == "phi" and i in candidates}
            defs, ups = set(phi_defs[block]), set()
            if block == self.blocks[0]:
                defs |= {arg for arg in self.fn.arguments if arg in candidates}
            for inst in instructions:
                if inst in candidates and inst.opcode != "phi":
                    touch(inst, position[inst])
                if self.leaves_frame(inst):
                    clobbers.append(position[inst])
                if self.calls_out(inst):
                    calls.append(position[inst])
                    # fcmp and float intrinsics may call two routines and keep
                    # their partial result between them.
                    if inst in candidates and (inst.opcode == "fcmp" or (
                            inst.opcode == "call" and list(inst.operands)[-1].name.startswith("llvm."))):
                        inner_calls.add(inst)
                if inst.opcode == "phi":
                    for value, pred in zip(inst.operands, inst.incoming_blocks):
                        if inst in candidates:
                            touch(inst, end[pred])
                        if value in candidates:
                            phi_uses.setdefault((pred, block), set()).add(value)
                            touch(value, end[pred])
                    if inst in candidates:
                        touch(inst, start[block])
                    continue
                for value in inst.operands:
                    if value in candidates:
                        touch(value, position[inst])
                        if value not in defs:
                            ups.add(value)
                if inst in candidates:
                    defs.add(inst)
            upward[block], defined[block] = ups, defs

        live_in = {block: set() for block in self.blocks}
        live_out = {block: set() for block in self.blocks}
        changed = True
        while changed:
            changed = False
            for block in reversed(self.blocks):
                out = set()
                for succ in successors[block]:
                    out |= live_in[succ] - phi_defs[succ]
                    out |= phi_uses.get((block, succ), set())
                inn = phi_defs[block] | upward[block] | (out - defined[block])
                if out != live_out[block] or inn != live_in[block]:
                    live_out[block], live_in[block] = out, inn
                    changed = True
        for block in self.blocks:
            for value in live_in[block]:
                touch(value, start[block])
            for value in live_out[block]:
                touch(value, end[block])

        intervals = []
        for value in values:
            if value not in lo or (value in arguments and hi[value] < 0):
                continue  # an unused argument needs no register
            if any(lo[value] < call < hi[value] for call in clobbers):
                continue
            intervals.append((lo[value], hi[value], value))
        intervals.sort(key=lambda interval: (interval[0], interval[1]))
        regs, active = {}, []
        scratch = list(reversed(_SCRATCH_VALUE_REGISTERS))
        saved = list(reversed(_SAVED_VALUE_REGISTERS))
        for first, last, value in intervals:
            still = []
            for interval in active:
                if interval[0] < first:
                    register = regs[interval[1]]
                    (scratch if register in _SCRATCH_VALUE_REGISTERS else saved).append(register)
                else:
                    still.append(interval)
            active = still
            # A value live across a call needs a callee-saved register.
            crosses = value in inner_calls or any(first < call < last for call in calls)
            pools = (saved,) if crosses else (scratch, saved)
            pool = next((pool for pool in pools if pool), None)
            if pool is not None:
                regs[value] = pool.pop()
                active.append((last, value))
                continue
            allowed = _SAVED_VALUE_REGISTERS if crosses else _SCRATCH_VALUE_REGISTERS + _SAVED_VALUE_REGISTERS
            victims = [interval for interval in active if regs[interval[1]] in allowed]
            if not victims:
                continue
            victim = max(victims, key=lambda interval: interval[0])
            if victim[0] > last:
                regs[value] = regs.pop(victim[1])
                active.remove(victim)
                active.append((last, value))
        return regs

    def check_type(self, ty, allow_void=False):
        if allow_void and str(ty) == "void":
            return
        bits = _bits(ty)
        if bits:
            if bits > 64 or 32 < bits < 64:
                self.fail(f"unsupported integer width i{bits}; supported widths are i1..i32 and i64")
            if ty.is_pointer and "addrspace(" in str(ty):
                self.fail("nonzero pointer address spaces are unsupported")
            return
        if ty.is_struct or ty.is_array:
            for element in ty.elements:
                self.check_type(element)
            return
        self.fail(f"unsupported type {ty} (vectors, half, fp128 and tokens are not supported)")

    def storage(self, ty):
        return max(4, _round(self.layout.size(ty)))

    def allocate(self, size, alignment=4):
        self.used = _round(self.used + max(size, 1), max(alignment, 4))
        return -self.used

    def alignment(self, inst, default):
        m = re.search(r"\balign\s+(\d+)", str(inst))
        a = int(m.group(1)) if m else default
        if a > 8:
            self.fail(f"stack alignment {a} exceeds the 8-byte ABI alignment")
        return a

    def load(self, value, reg=1, word=0):
        bits = _bits(value.type)
        if value in self.regs:
            self.c.move(reg, self.regs[value])
            return
        if value in self.slots:
            self.c.mem("LD", reg, 29, self.slots[value] + 4 * word)
            return
        if value.is_function or value.is_global or value.value_kind in (llvm.ValueKind.function, llvm.ValueKind.global_variable):
            if self.owner.abi2:
                self.load_symbol(value, reg)
                return
            imported = self.owner.imports.get(value.name)
            if imported == "function":
                self.fail(f"the address of imported function @{value.name} is a module descriptor, "
                          "not a code address; call it directly")
            if imported == "object":
                # The first descriptor word is the object's address.
                self.c.imm(reg, ("label", self.owner.slot_label(value.name)))
                self.c.mem("LD", reg, reg)
                return
            self.c.imm(reg, ("constant", "@" + self.quote_name(value.name)))
            return
        if not value.is_constant:
            self.fail(f"cannot materialize value {value}")
        if value.value_kind in (llvm.ValueKind.undef_value, llvm.ValueKind.poison_value) or (
                self.owner.abi2 and value.value_kind == llvm.ValueKind.constant_pointer_null):
            # Choosing zero is a valid concrete refinement of undef/poison.
            self.c.imm(reg, 0)
        elif self.owner.abi2 and value.value_kind not in (llvm.ValueKind.constant_fp, llvm.ValueKind.constant_int):
            self.owner.need_references(str(value))
            if bits:
                shift = 32 if bits > 32 and word == 0 else 0
                self.c.imm(reg, ("constant", str(value), shift))
            else:
                self.c.imm(reg, ("bytes", (value.type, str(value), word * 4)))
        elif bits:
            shift = 32 if bits > 32 and word == 0 else 0
            if value.value_kind == llvm.ValueKind.constant_fp:
                self.c.imm(reg, fp.literal_bits(value.type, str(value).partition(" ")[2]) >> shift)
            elif value.value_kind == llvm.ValueKind.constant_int:
                self.c.imm(reg, value.get_constant_value() >> shift)
            else:
                self.c.imm(reg, ("constant", str(value), shift))
        else:
            self.c.imm(reg, ("bytes", (value.type, str(value), word * 4)))

    def load_symbol(self, value, reg):
        """The address a function or global name stands for under call ABI 2:
        a function's is that of its descriptor (spec_WAX_v4.md §11.2)."""
        name = value.name
        if name in self.owner.imports:
            self.owner.need_import(name)
            self.c.imm(reg, ("got", name))
        elif name in self.owner.weak_null:
            self.c.imm(reg, 0)
        else:
            if name in self.owner.definitions:
                self.owner.need_descriptor(name)
            self.c.imm(reg, ("constant", "@" + self.quote_name(name)))

    @staticmethod
    def quote_name(name):
        return '"' + name.replace("\\", "\\5C").replace('"', "\\22") + '"'

    def store(self, value, reg=1, word=0):
        if value in self.regs:
            self.c.move(self.regs[value], reg)
            return
        self.c.mem("ST", reg, 29, self.slots[value] + word * 4)

    @staticmethod
    def is_zero(value):
        return (value.value_kind == llvm.ValueKind.constant_int and value.get_constant_value() == 0
                or value.value_kind == llvm.ValueKind.constant_pointer_null)

    def operand(self, value, scratch):
        """Register holding the 32-bit `value`: R0 for zero, the value's own
        register, or `scratch` after loading it. Only `scratch` may be
        modified by the caller."""
        if value in self.regs:
            return self.regs[value]
        if self.is_zero(value):
            return 0
        self.load(value, scratch)
        return scratch

    def destination(self, inst, scratch=1):
        """Register to compute `inst` into; `finish` stores it if needed. It
        never equals an operand register of `inst` (their ranges touch)."""
        return self.regs.get(inst, scratch)

    def finish(self, inst, reg):
        if inst not in self.regs:
            self.store(inst, reg)

    def copy_into(self, src, dst):
        """Copy the value `src` into the SSA value `dst` (register or slot)."""
        for w in range(self.storage(dst.type) // 4):
            self.load(src, 1, w)
            self.store(dst, 1, w)

    def copy(self, src, dst_offset, ty=None):
        ty = src.type if ty is None else ty
        for w in range(self.storage(ty) // 4):
            self.load(src, 1, w)
            self.c.mem("ST", 1, 29, dst_offset + 4 * w)

    def narrow(self, reg, bits):
        if bits < 32:
            self.c.imm(9, (1 << bits) - 1)
            self.c.emit(f"AND R{reg}, R{reg}, R9")

    def signed(self, reg, bits):
        if bits < 32:
            self.c.imm(9, 32 - bits)
            self.c.emit(f"SLL R{reg}, R{reg}, R9")
            self.c.emit(f"SRA R{reg}, R{reg}, R9")

    def emit(self):
        c = self.c
        start = c.pc
        c.label(symbol(self.fn.name))
        c.add_const(28, 28, -8)
        c.mem("ST", 29, 28)
        c.mem("ST", 31, 28, 4)
        c.move(29, 28)
        c.add_const(28, 28, -self.frame_size)
        for register, slot in self.saved_registers.items():
            c.mem("ST", register, 29, slot)
        offset = 8
        for arg in self.fn.arguments:
            for w in range(self.storage(arg.type) // 4):
                c.mem("LD", 1, 29, offset + 4 * w)
                if self.owner.abi2 and 0 < _bits(arg.type) < 32:
                    self.narrow(1, _bits(arg.type))  # the caller may have sign-extended it
                self.store(arg, 1, w)
            offset += self.storage(arg.type)
        for block in self.blocks:
            c.label(self.labels[block])
            for inst in block.instructions:
                self.context = f"function @{self.fn.name}, block %{block.name or self.block_index[block]}, {str(inst).strip()}"
                self.instruction(inst, block)
        c.label(self.epilogue)
        for register, slot in self.saved_registers.items():
            c.mem("LD", register, 29, slot)
        c.move(28, 29)
        c.mem("LD", 31, 28, 4)
        c.mem("LD", 29, 28)
        c.add_const(28, 28, 8)
        c.emit("JR R31")
        if self.owner.abi2:
            end = symbol(self.fn.name) + "_end"  # offsets are known after relaxation
            c.label(end)
            self.owner.extents[self.fn.name] = (symbol(self.fn.name), end)
        else:
            self.owner.extents[self.fn.name] = (start, c.pc)

    def edge(self, source, target):
        # All reads precede all writes, including cycles such as a<-b,b<-a.
        phis = [i for i in target.instructions if i.opcode == "phi"]
        sources = []
        for phi in phis:
            incoming = list(phi.incoming_blocks)
            try:
                index = incoming.index(source)
            except ValueError:
                self.fail("phi lacks the predecessor edge")
            sources.append(list(phi.operands)[index])
        if sum(self.storage(phi.type) // 4 for phi in phis) <= 8:
            # Small parallel copy through R1..R8 (load() and store() use at
            # most R10/R11 as extra scratch).
            loaded, register = [], 1
            for phi, value in zip(phis, sources):
                for w in range(self.storage(phi.type) // 4):
                    self.load(value, register, w)
                    loaded.append((phi, w, register))
                    register += 1
            for phi, w, register in loaded:
                self.store(phi, register, w)
            self.c.jump(self.labels[target])
            return
        for phi, value in zip(phis, sources):
            self.copy(value, self.shadows[phi])
        for phi in phis:
            for w in range(self.storage(phi.type) // 4):
                self.c.mem("LD", 1, 29, self.shadows[phi] + w * 4)
                self.store(phi, 1, w)
        self.c.jump(self.labels[target])

    def instruction(self, inst, block):
        op, args, c = inst.opcode, list(inst.operands), self.c
        if op == "phi":
            return
        if op == "ret":
            if args:
                words = self.storage(args[0].type) // 4
                if words > 2:
                    self.fail("aggregate returns larger than 8 bytes require an explicit sret pointer")
                if words == 2:
                    self.load(args[0], 2, 0)
                    self.load(args[0], 1, 1)
                else:
                    self.load(args[0])
                    if self.signed_return:
                        self.signed(1, _bits(args[0].type))
            c.jump(self.epilogue)
        elif op == "br":
            if len(args) == 1:
                self.edge(block, args[0])
            else:
                condition = self.operand(args[0], 1)
                other = c.fresh("branch_false")
                c.emit(f"BEQ R{condition}, R0, {other}")
                # Edge copies may be large, so the short branch skips only an absolute jump.
                yes = c.fresh("branch_true")
                c.jump(yes)
                c.label(other)
                self.edge(block, args[1])
                c.label(yes)
                self.edge(block, args[2])
        elif op == "switch":
            self.switch(inst, block)
        elif op == "unreachable":
            # Execution here is undefined; trap rather than accidentally entering another block.
            c.emit("HALT")
            trap = c.fresh("unreachable")
            c.label(trap)
            c.jump(trap)
        elif op == "alloca":
            if inst in self.objects:
                c.add_const(1, 29, self.objects[inst])
            else:
                ty, _ = parse_type(_instruction_tail(inst), self.owner.module)
                if _bits(args[0].type) > 32:
                    self.fail("dynamic alloca count must fit i32")
                self.load(args[0])
                c.imm(2, self.layout.size(ty))
                c.emit("MUL R1, R1, R2")
                c.add_const(1, 1, 7)
                c.imm(2, 0xFFFFFFF8)
                c.emit("AND R1, R1, R2")
                c.emit("SUB R28, R28, R1")
                c.move(1, 28)
            self.store(inst)
        elif op in ("load", "store"):
            atomic = re.search(r"\batomic\b", _mask_identifiers(str(inst)))
            value, ptr = (inst, args[0]) if op == "load" else (args[0], args[1])
            base = self.operand(ptr, 3)
            bits = _bits(value.type)
            size = self.layout.size(value.type)
            if atomic:
                atomics.load_store(self, inst, op, value, base)
            elif bits and bits <= 32:
                self.scalar_memory(op, value, base, bits)
            elif bits:
                for w in range(2):
                    if op == "store":
                        self.load(value, 1, w)
                        c.mem("ST", 1, base, w * 4)
                    else:
                        c.mem("LD", 1, base, w * 4)
                        self.store(inst, 1, w)
            else:
                self.aggregate_memory(op, value, base, size)
        elif op in ("add", "sub", "mul", "sdiv", "udiv", "srem", "urem", "and", "or", "xor", "shl", "lshr", "ashr"):
            self.binary(inst, op, args)
        elif op == "icmp":
            self.compare(inst, args)
        elif op in ("trunc", "zext", "sext", "ptrtoint", "inttoptr", "bitcast", "addrspacecast"):
            self.cast(inst, args[0], op)
        elif op == "getelementptr":
            self.gep(inst, args)
        elif op == "select":
            self.load(args[0])
            no, done = c.fresh("select_no"), c.fresh("select_done")
            yes = c.fresh("select_yes")
            c.emit(f"BNE R1, R0, {yes}")
            c.jump(no)
            c.label(yes)
            for w in range(self.storage(inst.type) // 4):
                self.load(args[1], 1, w)
                self.store(inst, 1, w)
            c.jump(done)
            c.label(no)
            for w in range(self.storage(inst.type) // 4):
                self.load(args[2], 1, w)
                self.store(inst, 1, w)
            c.label(done)
        elif op == "call":
            self.call(inst, args)
        elif op in ("extractvalue", "insertvalue"):
            self.aggregate_value(inst, args, op)
        elif op in ("fadd", "fsub", "fmul", "fdiv", "frem", "fneg", "fcmp",
                    "fpext", "fptrunc", "fptosi", "fptoui", "sitofp", "uitofp"):
            self.float_op(inst, op, args)
        elif op == "fence":
            atomics.fence(self, inst)
        elif op == "cmpxchg":
            atomics.cmpxchg(self, inst, args)
        elif op == "atomicrmw":
            atomics.atomicrmw(self, inst, args)
        elif op == "freeze":
            self.copy_into(args[0], inst)
        else:
            self.fail(f"unsupported LLVM instruction {op}")

    def runtime_call(self, name, arguments):
        """Call the runtime routine `name`; `arguments` are LLVM values or
        (size, emit(offset)) pairs. Results are left in R1 (and R2, high)."""
        c = self.c
        if name not in self.owner.definitions or self.owner.imports.get(name):
            self.fail(f"floating point needs the runtime routine @{name}, which is not defined in this module")
        sizes = [a[0] if isinstance(a, tuple) else self.storage(a.type) for a in arguments]
        total = _round(sum(sizes), 8)
        c.add_const(28, 28, -total)
        offset = 0
        for argument, size in zip(arguments, sizes):
            if isinstance(argument, tuple):
                argument[1](offset)
            else:
                for word in range(size // 4):
                    self.load(argument, 1, word)
                    c.mem("ST", 1, 28, offset + word * 4)
            offset += size
        if self.owner.abi2:
            c.pseudo("call", None, symbol(name))
        else:
            c.imm(12, ("constant", "@" + self.quote_name(name)))
            c.emit("JALR R12")
        c.add_const(28, 28, total)

    def store_result(self, inst):
        if self.storage(inst.type) > 4:
            self.store(inst, 2, 0)
            self.store(inst, 1, 1)
        else:
            self.narrow(1, _bits(inst.type))
            self.store(inst)

    def clamp_saturated(self, bits, signed):
        """Clamp the saturated 32-bit value in R1 to a narrower result's range."""
        c = self.c
        if bits >= 32:
            return
        bounds = (((1 << (bits - 1)) - 1, -(1 << (bits - 1))) if signed else ((1 << bits) - 1, None))
        compare = "SLT" if signed else "SLTU"
        for bound, above in ((bounds[0], True), (bounds[1], False)):
            if bound is None:
                continue
            done = c.fresh("sat_clamp")
            c.imm(9, bound & 0xFFFFFFFF)
            c.emit(f"{compare} R10, R9, R1" if above else f"{compare} R10, R1, R9")
            c.emit(f"BEQ R10, R0, {done}")
            c.move(1, 9)
            c.label(done)

    def native_float(self, inst, args):
        """A binary32 instruction or intrinsic `fp.native` accepts. Only the
        scratch registers R1..R3 and R9 are used."""
        c = self.c
        op = inst.opcode
        if op == "fcmp":
            self.native_compare(inst, args)
            return
        if op in ("sitofp", "uitofp"):
            bits = _bits(args[0].type)
            self.load(args[0], 1)
            if bits < 32:
                self.signed(1, bits) if op == "sitofp" else self.narrow(1, bits)
            c.emit("FSTF R1, R1" if op == "sitofp" else "FUTF R1, R1")
            self.store(inst)
            return
        name = list(inst.operands)[-1].name if op == "call" else ""
        if op in ("fptosi", "fptoui"):
            # Out of range and NaN are poison here: the instruction's result will do.
            self.load(args[0], 1)
            c.emit("FFTS R1, R1" if op == "fptosi" else "FFTU R1, R1")
            self.narrow(1, _bits(inst.type))
        elif name.startswith(("llvm.fptosi.sat.", "llvm.fptoui.sat.")):
            signed = name.startswith("llvm.fptosi.")
            self.load(args[0], 1)
            c.emit("FEQ R2, R1, R1")  # 0 only for NaN, which LLVM maps to 0
            c.emit("FFTS R1, R1" if signed else "FFTU R1, R1")
            c.emit("SUB R2, R0, R2")
            c.emit("AND R1, R1, R2")
            self.clamp_saturated(_bits(inst.type), signed)
            self.narrow(1, _bits(inst.type))
        else:
            if op == "call":
                mnemonic = fp.NATIVE_INTRINSICS[name.split(".")[1]]
            else:
                mnemonic = "F" + op[1:].upper()
            count = {"FSQRT": 1, "FMAD": 3}.get(mnemonic, 2)
            for index in range(count):
                self.load(args[index], index + 1)
            c.emit(f"{mnemonic} R1, " + ", ".join(f"R{index + 1}" for index in range(count)))
        self.store(inst)

    # fcmp predicate -> (instruction, swap the operands, negate the result).
    _NATIVE_COMPARE = {
        "oeq": ("FEQ", False, False), "une": ("FEQ", False, True),
        "olt": ("FLT", False, False), "uge": ("FLT", False, True),
        "ogt": ("FLT", True, False), "ule": ("FLT", True, True),
        "ole": ("FLE", False, False), "ugt": ("FLE", False, True),
        "oge": ("FLE", True, False), "ult": ("FLE", True, True),
    }

    def native_compare(self, inst, args):
        c = self.c
        predicate = fp.comparison_predicate(inst)
        if predicate in ("true", "false"):
            c.imm(1, 1 if predicate == "true" else 0)
            self.store(inst)
            return
        self.load(args[0], 1)
        self.load(args[1], 2)
        if predicate in self._NATIVE_COMPARE:
            mnemonic, swap, negate = self._NATIVE_COMPARE[predicate]
            c.emit(f"{mnemonic} R1, " + ("R2, R1" if swap else "R1, R2"))
        elif predicate in ("ord", "uno"):
            c.emit("FEQ R1, R1, R1")
            c.emit("FEQ R2, R2, R2")
            c.emit("AND R1, R1, R2")
            negate = predicate == "uno"
        else:  # one, ueq: ordered and unequal is one of the two strict orders
            c.emit("FLT R3, R1, R2")
            c.emit("FLT R1, R2, R1")
            c.emit("OR R1, R1, R3")
            negate = predicate == "ueq"
        if negate:
            c.imm(9, 1)
            c.emit("XOR R1, R1, R9")
        self.store(inst)

    def float_op(self, inst, op, args):
        c = self.c
        if self.owner.fpu and fp.native(inst):
            self.native_float(inst, args)
            return
        if op == "fneg":
            self.load(args[0], 1, 0)  # sign bit of the (high) first word
            c.imm(2, 0x80000000)
            c.emit("XOR R1, R1, R2")
            self.store(inst, 1, 0)
            if self.storage(inst.type) > 4:
                self.load(args[0], 1, 1)
                self.store(inst, 1, 1)
            return
        if op == "fcmp":
            self.float_compare(inst, args)
            return
        if op in ("sitofp", "uitofp"):
            bits = _bits(args[0].type)
            if bits > 32:
                operand = args[0]
            else:
                def narrowed(offset):
                    self.load(args[0], 1)
                    self.signed(1, bits) if op == "sitofp" else self.narrow(1, bits)
                    c.mem("ST", 1, 28, offset)
                operand = (4, narrowed)
            self.runtime_call(fp.instruction_routines(inst)[0], [operand])
        else:
            self.runtime_call(fp.instruction_routines(inst)[0], list(args))
        self.store_result(inst)

    def float_compare(self, inst, args):
        c = self.c
        predicate = fp.comparison_predicate(inst)
        join, clauses = fp.PREDICATES[predicate]
        if not clauses:
            c.imm(1, 1 if predicate == "true" else 0)
            self.store(inst)
            return
        for index, ((_, test), routine) in enumerate(zip(clauses, fp.instruction_routines(inst))):
            self.runtime_call(routine, list(args))
            # R1 is the routine's signed result: reduce it to 0/1.
            if test in ("==", ">=", "<="):
                c.emit({"==": "SLTU R1, R0, R1", ">=": "SLT R1, R1, R0", "<=": "SLT R1, R0, R1"}[test])
                c.imm(9, 1)
                c.emit("XOR R1, R1, R9")
            else:
                c.emit({"!=": "SLTU R1, R0, R1", "<": "SLT R1, R1, R0", ">": "SLT R1, R0, R1"}[test])
            if index:
                self.load(inst, 2)
                c.emit(f"{'AND' if join == 'and' else 'OR'} R1, R1, R2")
            self.store(inst)

    def float_intrinsic(self, inst, name, values):
        c = self.c
        base = name.split(".")[1]
        words = self.storage(inst.type) // 4
        if base in ("fabs", "copysign"):
            c.imm(9, 0x7FFFFFFF)
            self.load(values[0], 1, 0)
            c.emit("AND R1, R1, R9")
            if base == "copysign":
                self.load(values[1], 2, 0)
                c.imm(9, 0x80000000)
                c.emit("AND R2, R2, R9")
                c.emit("OR R1, R1, R2")
            self.store(inst, 1, 0)
            if words > 1:
                self.load(values[0], 1, 1)
                self.store(inst, 1, 1)
            return
        routines = fp.intrinsic_routines(name, inst.type)
        if base == "fmuladd":
            # Not fused: mul then add (fmuladd allows either).
            self.runtime_call(routines[0], values[:2])
            self.store_result(inst)
            self.runtime_call(routines[1], [inst, values[2]])
        else:
            self.runtime_call(routines[0], values)
        self.store_result(inst)

    def scalar_memory(self, op, value, base, bits):
        c = self.c
        size = (bits + 7) // 8
        mnemonic = {1: "B", 2: "H", 4: ""}.get(size)
        if op == "store":
            if mnemonic is not None:
                c.mem("ST" + mnemonic, self.operand(value, 1), base)
                return
            self.load(value)
            if True:
                for j in range(size):
                    c.imm(9, 8 * (size - j - 1))
                    c.emit("SRL R2, R1, R9")
                    c.mem("STB", 2, base, j)
        else:
            if mnemonic is not None:
                target = self.destination(value)
                c.mem("LD" + mnemonic, target, base)
                self.narrow(target, bits)
                self.finish(value, target)
                return
            if True:
                c.move(1, 0)
                for j in range(size):
                    c.mem("LDB", 2, base, j)
                    c.imm(9, 8 * (size - j - 1))
                    c.emit("SLL R2, R2, R9")
                    c.emit("OR R1, R1, R2")
            self.narrow(1, bits)
            self.store(value)

    def aggregate_memory(self, op, value, base, size):
        c = self.c
        for offset in range(0, size, 4):
            count = min(4, size - offset)
            if op == "store":
                self.load(value, 1, offset // 4)
                if count == 4:
                    c.mem("ST", 1, base, offset)
                else:
                    for j in range(count):
                        c.imm(9, 24 - 8 * j)
                        c.emit("SRL R2, R1, R9")
                        c.mem("STB", 2, base, offset + j)
            else:
                if count == 4:
                    c.mem("LD", 1, base, offset)
                else:
                    c.imm(1, 0)
                    for j in range(count):
                        c.mem("LDB", 2, base, offset + j)
                        c.imm(9, 24 - 8 * j)
                        c.emit("SLL R2, R2, R9")
                        c.emit("OR R1, R1, R2")
                self.store(value, 1, offset // 4)

    def binary(self, inst, op, args):
        bits, c = _bits(inst.type), self.c
        if bits > 32:
            self.wide_binary(inst, op, args)
            return
        target = self.destination(inst)
        a = self.operand(args[0], 1)
        constant = args[1].value_kind == llvm.ValueKind.constant_int
        if op in ("add", "sub") and constant:
            amount = args[1].get_constant_value(signed_int=True)
            amount = -amount if op == "sub" else amount
            if -32768 <= amount <= 32767:
                c.emit(f"ADDI R{target}, R{a}, {amount}")
                self.narrow(target, bits)
                self.finish(inst, target)
                return
        if op in ("sdiv", "srem", "ashr") and bits < 32:
            c.move(1, a)
            a = 1
            self.signed(1, bits)
        b = self.operand(args[1], 2)
        if op in ("sdiv", "srem") and bits < 32:
            c.move(2, b)
            b = 2
            self.signed(2, bits)
        mnemonics = {"add": "ADD", "sub": "SUB", "mul": "MUL", "sdiv": "DIV", "udiv": "DIVU", "srem": "MOD", "and": "AND", "or": "OR", "xor": "XOR", "shl": "SLL", "lshr": "SRL", "ashr": "SRA"}
        if op == "urem":
            c.emit(f"DIVU R3, R{a}, R{b}")
            c.emit(f"MUL R3, R3, R{b}")
            c.emit(f"SUB R{target}, R{a}, R3")
        else:
            c.emit(f"{mnemonics[op]} R{target}, R{a}, R{b}")
        self.narrow(target, bits)
        self.finish(inst, target)

    def wide_binary(self, inst, op, args):
        c = self.c
        self.load(args[0], 2, 0)
        self.load(args[0], 1, 1)
        self.load(args[1], 4, 0)
        self.load(args[1], 3, 1)
        if op == "add":
            c.emit("ADD R5, R1, R3")
            c.emit("SLTU R6, R5, R1")
            c.emit("ADD R2, R2, R4")
            c.emit("ADD R2, R2, R6")
            c.move(1, 5)
        elif op == "sub":
            c.emit("SLTU R6, R1, R3")
            c.emit("SUB R1, R1, R3")
            c.emit("SUB R2, R2, R4")
            c.emit("SUB R2, R2, R6")
        elif op in ("and", "or", "xor"):
            c.emit(f"{op.upper()} R1, R1, R3")
            c.emit(f"{op.upper()} R2, R2, R4")
        elif op == "mul":
            c.emit("MULH R5, R1, R3")
            c.imm(9, 31)
            c.emit("SRA R6, R1, R9")
            c.emit("AND R6, R6, R3")
            c.emit("ADD R5, R5, R6")
            c.emit("SRA R6, R3, R9")
            c.emit("AND R6, R6, R1")
            c.emit("ADD R5, R5, R6")
            c.emit("MUL R2, R2, R3")
            c.emit("MUL R4, R4, R1")
            c.emit("ADD R2, R2, R4")
            c.emit("ADD R2, R2, R5")
            c.emit("MUL R1, R1, R3")
        elif op in ("shl", "lshr", "ashr"):
            self.wide_shift(op)
        elif op in ("udiv", "urem", "sdiv", "srem"):
            self.wide_divide(op)
        else:
            self.fail(f"unsupported i64 operation {op}")
        self.store(inst, 2, 0)
        self.store(inst, 1, 1)

    def wide_shift(self, op):
        c = self.c
        done, large = c.fresh("shift_done"), c.fresh("shift_large")
        c.emit(f"BEQ R3, R0, {done}")
        c.imm(5, 32)
        c.emit("SLTU R6, R3, R5")
        c.emit(f"BEQ R6, R0, {large}")
        c.emit("SUB R5, R5, R3")
        if op == "shl":
            c.emit("SRL R6, R1, R5")
            c.emit("SLL R2, R2, R3")
            c.emit("OR R2, R2, R6")
            c.emit("SLL R1, R1, R3")
        else:
            c.emit("SLL R6, R2, R5")
            c.emit("SRL R1, R1, R3")
            c.emit("OR R1, R1, R6")
            c.emit(f"{'SRA' if op == 'ashr' else 'SRL'} R2, R2, R3")
        c.emit(f"JMP {done}")
        c.label(large)
        c.add_const(3, 3, -32)
        if op == "shl":
            c.emit("SLL R2, R1, R3")
            c.move(1, 0)
        else:
            c.emit(f"{'SRA' if op == 'ashr' else 'SRL'} R1, R2, R3")
            if op == "ashr":
                c.imm(9, 31)
                c.emit("SRA R2, R2, R9")
            else:
                c.move(2, 0)
        c.label(done)

    def negate_pair(self, low, high):
        c = self.c
        c.emit(f"SLTU R8, R0, R{low}")
        c.emit(f"SUB R{low}, R0, R{low}")
        c.emit(f"SUB R{high}, R0, R{high}")
        c.emit(f"SUB R{high}, R{high}, R8")

    def wide_divide(self, op):
        c = self.c
        signed = op.startswith("s")
        if signed:
            c.imm(9, 31)
            c.emit("SRL R12, R2, R9")
            c.emit("SRL R11, R4, R9")
            c.emit("XOR R11, R11, R12")
            a, b = c.fresh("div_abs_a"), c.fresh("div_abs_b")
            c.emit(f"BEQ R12, R0, {a}")
            self.negate_pair(1, 2)
            c.label(a)
            c.emit("SLT R8, R4, R0")
            c.emit(f"BEQ R8, R0, {b}")
            self.negate_pair(3, 4)
            c.label(b)
        c.move(5, 0)
        c.move(6, 0)
        c.imm(7, 64)
        loop, subtract, skip = c.fresh("div_loop"), c.fresh("div_sub"), c.fresh("div_skip")
        c.label(loop)
        c.imm(9, 31)
        c.emit("SRL R10, R6, R9")  # 65th remainder bit
        c.emit("SRL R8, R5, R9")
        c.imm(9, 1)
        c.emit("SLL R6, R6, R9")
        c.emit("OR R6, R6, R8")
        c.imm(9, 31)
        c.emit("SRL R8, R2, R9")
        c.imm(9, 1)
        c.emit("SLL R5, R5, R9")
        c.emit("OR R5, R5, R8")
        c.imm(9, 31)
        c.emit("SRL R8, R1, R9")
        c.imm(9, 1)
        c.emit("SLL R2, R2, R9")
        c.emit("OR R2, R2, R8")
        c.emit("SLL R1, R1, R9")
        c.emit(f"BNE R10, R0, {subtract}")
        c.emit("SLTU R8, R6, R4")
        c.emit(f"BNE R8, R0, {skip}")
        c.emit("SLTU R8, R4, R6")
        c.emit(f"BNE R8, R0, {subtract}")
        c.emit("SLTU R8, R5, R3")
        c.emit(f"BNE R8, R0, {skip}")
        c.label(subtract)
        c.emit("SLTU R8, R5, R3")
        c.emit("SUB R5, R5, R3")
        c.emit("SUB R6, R6, R4")
        c.emit("SUB R6, R6, R8")
        c.add_const(1, 1, 1)
        c.label(skip)
        c.add_const(7, 7, -1)
        c.emit(f"BNE R7, R0, {loop}")
        if op.endswith("rem"):
            c.move(1, 5)
            c.move(2, 6)
        if signed:
            done = c.fresh("div_sign_done")
            sign = 12 if op == "srem" else 11
            c.emit(f"BEQ R{sign}, R0, {done}")
            self.negate_pair(1, 2)
            c.label(done)

    def compare(self, inst, args):
        c = self.c
        predicate = _instruction_tail(inst).split()
        pred = predicate[1] if predicate[0] == "samesign" else predicate[0]
        if pred not in {"eq", "ne", "slt", "sle", "sgt", "sge", "ult", "ule", "ugt", "uge"}:
            self.fail(f"unsupported comparison predicate {pred}")
        bits = _bits(args[0].type)
        wide = bits > 32
        if not wide:
            self.narrow_compare(inst, pred, args, bits)
            return
        self.load(args[0], 1, 1 if wide else 0)
        self.load(args[1], 3, 1 if wide else 0)
        if wide:
            self.load(args[0], 2, 0)
            self.load(args[1], 4, 0)
        if pred in ("eq", "ne"):
            c.emit("XOR R1, R1, R3")
            if wide:
                c.emit("XOR R2, R2, R4")
                c.emit("OR R1, R1, R2")
            c.emit("SLTU R1, R0, R1")
            if pred == "eq":
                c.imm(9, 1)
                c.emit("XOR R1, R1, R9")
        else:
            signed = pred.startswith("s")
            swap = pred[1:] in ("gt", "le")
            invert = pred[1:] in ("ge", "le")
            if not wide and signed:
                self.signed(1, bits)
                self.signed(3, bits)
            a, b = (3, 1) if swap else (1, 3)
            if wide:
                ah, bh = (4, 2) if swap else (2, 4)
                c.emit(f"SLTU R5, R{a}, R{b}")
                c.emit(f"XOR R6, R{ah}, R{bh}")
                c.emit("SLTU R6, R0, R6")
                c.imm(9, 1)
                c.emit("XOR R6, R6, R9")
                c.emit("AND R5, R5, R6")
                c.emit(f"{'SLT' if signed else 'SLTU'} R1, R{ah}, R{bh}")
                c.emit("OR R1, R1, R5")
            else:
                c.emit(f"{'SLT' if signed else 'SLTU'} R1, R{a}, R{b}")
            if invert:
                c.imm(9, 1)
                c.emit("XOR R1, R1, R9")
        self.store(inst)

    def narrow_compare(self, inst, pred, args, bits):
        c = self.c
        signed = pred.startswith("s")
        a = self.operand(args[0], 1)
        b = self.operand(args[1], 3)
        if signed and bits < 32:
            c.move(1, a)
            c.move(3, b)
            a, b = 1, 3
            self.signed(1, bits)
            self.signed(3, bits)
        target = self.destination(inst)
        if pred in ("eq", "ne"):
            c.emit(f"XOR R{target}, R{a}, R{b}")
            c.emit(f"SLTU R{target}, R0, R{target}")
            invert = pred == "eq"
        else:
            if pred[1:] in ("gt", "le"):
                a, b = b, a
            c.emit(f"{'SLT' if signed else 'SLTU'} R{target}, R{a}, R{b}")
            invert = pred[1:] in ("ge", "le")
        if invert:
            c.imm(9, 1)
            c.emit(f"XOR R{target}, R{target}, R9")
        self.finish(inst, target)

    def cast(self, inst, source, op):
        c = self.c
        src, dst = _bits(source.type), _bits(inst.type)
        if not src or not dst:
            self.fail("aggregate bitcasts are unsupported")
        if "addrspace(" in str(source.type) or "addrspace(" in str(inst.type):
            self.fail("nonzero address spaces are unsupported")
        self.load(source, 1, 1 if src > 32 else 0)
        if op == "sext":
            self.signed(1, min(src, 32))
        if dst > 32:
            if src > 32:
                self.load(source, 2, 0)
            elif op == "sext":
                c.imm(9, 31)
                c.emit("SRA R2, R1, R9")
            else:
                c.move(2, 0)
            self.store(inst, 2, 0)
            self.store(inst, 1, 1)
        else:
            self.narrow(1, dst)
            self.store(inst)

    def gep(self, inst, args):
        c = self.c
        text = _instruction_tail(inst)
        text = re.sub(r"^(?:(?:inbounds|nuw|nusw)\s+)+", "", text)
        ty, _ = parse_type(text, self.owner.module)
        address = self.operand(args[0], 3)  # R3 once it has been modified
        offset = 0
        for index, value in enumerate(args[1:]):
            if index > 0 and ty.is_struct:
                if value.value_kind != llvm.ValueKind.constant_int:
                    self.fail("GEP struct index must be constant")
                field = value.get_constant_value()
                offset += self.layout.offset(ty, field)
                ty = list(ty.elements)[field]
                continue
            if index > 0:
                if not ty.is_array:
                    self.fail(f"GEP cannot index through {ty}")
                ty = list(ty.elements)[0]
            size = self.layout.size(ty)
            bits = _bits(value.type)
            if value.value_kind == llvm.ValueKind.constant_int:
                # The address arithmetic wraps at 32 bits, like the MUL/ADD form.
                offset += value.get_constant_value(signed_int=True) * size
                continue
            if size == 0:
                continue
            if bits > 32:
                self.load(value, 1, 1)
                scaled = 1
            else:
                scaled = self.operand(value, 1)
                if bits < 32:
                    c.move(1, scaled)
                    scaled = 1
                    self.signed(1, bits)
            if size & (size - 1) == 0:
                if size > 1:
                    c.imm(2, size.bit_length() - 1)
                    c.emit(f"SLL R1, R{scaled}, R2")
                    scaled = 1
            else:
                c.imm(2, size)
                c.emit(f"MUL R1, R{scaled}, R2")
                scaled = 1
            c.emit(f"ADD R3, R{address}, R{scaled}")
            address = 3
        offset = ((offset & 0xFFFFFFFF) ^ 0x80000000) - 0x80000000
        target = self.destination(inst, 3)
        if offset:
            c.add_const(target, address, offset)
        else:
            c.move(target, address)
        self.finish(inst, target)

    def switch(self, inst, block):
        c, args = self.c, list(inst.operands)
        # LLVM's C operand iterator does not reliably expose switch case constants.
        # Parse only this small, verified textual instruction grammar.
        text = str(inst)
        case_list = re.search(r"\[(.*)\]", text, re.S)
        case_text = case_list[1] if case_list else ""
        case_pattern = re.compile(
            r"(i\d+)\s+(true|false|-?\d+)\s*,\s*label\s+"
            r"(%(?:\"(?:[^\"\\]|\\.)*\"|[-a-zA-Z$._0-9]+))")
        cases = list(case_pattern.finditer(case_text))
        if re.sub(case_pattern, "", case_text).strip():
            self.fail(f"unsupported switch case syntax: {case_text}")
        cases = [match.groups() for match in cases]
        labels = {"%" + self.quote_name(b.name): b for b in self.blocks if b.name}
        labels.update({"%" + b.name: b for b in self.blocks if b.name})
        # Unnamed blocks have empty ValueRef names; use their printed slot label.
        labels.update({"%" + b.label: b for b in self.blocks if b.label is not None})
        bits = _bits(args[0].type)
        destinations = []
        for ty, literal, target in cases:
            if target not in labels:
                self.fail(f"cannot resolve switch destination {target}")
            label, next_case = c.fresh("switch_case"), c.fresh("switch_next")
            self.load(args[0], 1, 1 if bits > 32 else 0)
            value = (1 if literal == "true" else 0 if literal == "false" else int(literal))
            value &= (1 << bits) - 1
            c.imm(2, value)
            c.emit(f"BNE R1, R2, {next_case}")
            if bits > 32:
                self.load(args[0], 1, 0)
                c.imm(2, value >> 32)
                c.emit(f"BNE R1, R2, {next_case}")
            c.jump(label)
            c.label(next_case)
            destinations.append((label, labels[target]))
        self.edge(block, args[1])
        for label, target in destinations:
            c.label(label)
            self.edge(block, target)

    def aggregate_value(self, inst, args, op):
        c = self.c
        fields = split_top(_instruction_tail(inst))
        indices = [int(x.strip()) for x in fields[2 if op == "insertvalue" else 1:]]
        ty, offset = args[0].type, 0
        for index in indices:
            if ty.is_struct:
                offset += self.layout.offset(ty, index)
                ty = list(ty.elements)[index]
            elif ty.is_array:
                ty = list(ty.elements)[0]
                offset += self.layout.size(ty) * index
            else:
                self.fail("invalid aggregate value index")
        if op == "insertvalue":
            self.copy(args[0], self.slots[inst])
            self.load(args[1], 1, 0)
            c.add_const(3, 29, self.slots[inst] + offset)
            bits = _bits(ty)
            if bits and bits <= 32:
                self.scalar_memory("store", args[1], 3, bits)
            else:
                self.aggregate_memory("store", args[1], 3, self.layout.size(ty))
        else:
            # An aggregate constant need not already occupy a frame slot.
            if args[0] not in self.slots:
                base = self.materialized[inst]
                self.copy(args[0], base)
            else:
                base = self.slots[args[0]]
            c.add_const(3, 29, base + offset)
            bits = _bits(ty)
            if bits and bits <= 32:
                self.scalar_memory("load", inst, 3, bits)
            else:
                self.aggregate_memory("load", inst, 3, self.layout.size(ty))

    def call(self, inst, args):
        c, target, values = self.c, args[-1], args[:-1]
        name = target.name if target.value_kind == llvm.ValueKind.function else ""
        text = str(inst)
        if target.value_kind == llvm.ValueKind.inline_asm:
            # Only the empty template without outputs: the compiler barrier of
            # core::hint::black_box and `asm volatile("" ::: "memory")`. Every value
            # already lives in memory here, so it needs no code.
            if inst.is_void and re.search(r'\basm\s+(?:sideeffect\s+)?(?:alignstack\s+)?""\s*,', text):
                return
            self.fail("inline assembly is unsupported (only an empty barrier without outputs)")
        syntax = _mask_identifiers(text)
        if re.search(r"\b(?:musttail|(?!(?:ccc|fastcc)\b)[a-zA-Z_0-9]+cc|spir_func|spir_kernel|ptx_kernel|ptx_device|amdgpu_[a-z_]+|cc\s+\d+)\b", syntax):
            self.fail("unsupported call convention or musttail call")
        fixed = self.fixed_argument_count(text)
        if re.search(r"\b(?:inalloca|preallocated|byref|nest|swiftself|swifterror|swiftasync)\b", syntax):
            self.fail("unsupported ABI call argument attribute")
        if re.search(r"\[\s*\"", text):
            self.fail("call operand bundles are unsupported")
        if name in _INTRINSICS:
            self.privilege_intrinsic(inst, name, values)
            return
        if name in _SETJMP_NAMES and name not in self.owner.definitions:
            self.jump_buffer_call(inst, name, values)
            return
        if name.startswith("llvm."):
            self.intrinsic(inst, name, values)
            return
        imported = name and self.owner.imports.get(name)
        if imported == "object":
            self.fail(f"@{name} is imported as an object, not a function")
        if name and not imported and name not in self.owner.weak_null:
            if name not in self.owner.definitions:
                self.fail(f"undefined external function @{name}; freestanding modules must provide a definition")
        if not inst.is_void and self.storage(inst.type) > 8:
            self.fail("aggregate call results larger than 8 bytes require an sret pointer")
        # LLVM byval means the callee may mutate a private caller-created copy.
        # Locate byval types in the textual parameter list, preserving nesting.
        byvals = {}
        call_args = self.call_argument_text(text)
        for index, part in enumerate(call_args):
            m = re.search(r"\bbyval\(", part)
            if m:
                ty, rest = parse_type(part[m.end():], self.owner.module)
                if not rest.lstrip().startswith(")"):
                    self.fail("malformed byval type")
                byvals[index] = ty
        # Offsets of the arguments. Variadic arguments are aligned to their
        # type (at most 8) so the callee's inline va_arg code finds them.
        offsets, arg_bytes = [], 0
        for index, value in enumerate(values):
            if fixed is not None and index >= fixed:
                if index in byvals:
                    self.fail("by-value aggregate arguments cannot be passed to variadic parameters")
                arg_bytes = _round(arg_bytes, min(8, self.layout.align(value.type)))
            offsets.append(arg_bytes)
            arg_bytes += self.storage(value.type)
        if imported and fixed is not None and not self.owner.abi2:
            self.fail("variadic functions cannot cross a module boundary")
        total, copies = arg_bytes, {}
        for index, ty in byvals.items():
            total = _round(total, min(8, self.layout.align(ty)))
            copies[index] = total
            total += self.layout.size(ty)
        total = _round(total, 8)
        c.add_const(28, 28, -total)
        for index, value in enumerate(values):
            offset = offsets[index]
            if index in copies:
                self.load(value, 3)
                c.add_const(4, 28, copies[index])
                self.byte_copy(self.layout.size(byvals[index]))
                c.add_const(1, 28, copies[index])
                c.mem("ST", 1, 28, offset)
            else:
                for word in range(self.storage(value.type) // 4):
                    self.load(value, 1, word)
                    if (self.owner.abi2 and 0 < _bits(value.type) < 32 and index < len(call_args)
                            and re.search(r"\bsignext\b", _mask_identifiers(call_args[index]))):
                        self.signed(1, _bits(value.type))
                    c.mem("ST", 1, 28, offset + word * 4)
        if self.owner.abi2:
            if imported and byvals:
                self.fail("by-value aggregate arguments cannot cross a module boundary")
            if name and name in self.owner.definitions and not imported:
                c.pseudo("call", None, symbol(name))
            else:
                if imported:
                    self.owner.need_import(name)
                    c.imm(12, ("got", name))
                elif name:
                    c.imm(12, 0)  # a weak function that nothing defines
                else:
                    self.load(target, 12)
                self.descriptor_call()
        elif imported:
            if byvals:
                self.fail("by-value aggregate arguments cannot cross a module boundary")
            # Call ABI 1 inter-module call: read both descriptor words, save
            # our R30, enter with R30 = the provider's origin, restore after.
            c.imm(11, ("label", self.owner.slot_label(name)))
            c.mem("LD", 12, 11)
            c.mem("LD", 13, 11, 4)
            c.mem("ST", _ORIGIN, 29, self.saved_origin)
            c.move(_ORIGIN, 13)
            c.emit("JALR R12")
            c.mem("LD", _ORIGIN, 29, self.saved_origin)
        else:
            self.load(target, 12)
            c.emit("JALR R12")
        c.add_const(28, 28, total)
        if not inst.is_void:
            if self.storage(inst.type) > 4:
                self.store(inst, 2, 0)
                self.store(inst, 1, 1)
            else:
                self.narrow(1, _bits(inst.type) or 32)
                self.store(inst)

    def descriptor_call(self):
        """Calls the function whose descriptor R12 points at: enter with R30 =
        its module's DATA base and restore ours (spec_WAX_v4.md §11.2)."""
        c = self.c
        c.mem("ST", _ORIGIN, 29, self.saved_origin)
        c.mem("LD", 11, 12, 4)
        c.mem("LD", 12, 12)
        c.move(_ORIGIN, 11)
        c.emit("JALR R12")
        c.mem("LD", _ORIGIN, 29, self.saved_origin)

    def constant_operand(self, value, what, valid):
        if value.value_kind != llvm.ValueKind.constant_int:
            self.fail(f"{what} must be an integer constant")
        number = value.get_constant_value() & 0xFFFFFFFF
        if number not in valid:
            self.fail(f"{what} {number:#x} is out of range")
        return number

    def jump_buffer_call(self, inst, name, values):
        """setjmp and longjmp, expanded at the call site (doc/spec_pkcl.md §7 G7).

        Every value lives in the frame, addressed from FP, so a jump buffer only needs SP, FP
        and the resume address: words 0, 1 and 2 of the buffer. setjmp stores the result slot
        after the label, which longjmp reaches with R1 = the value.
        """
        c = self.c
        if name in _SETJMP_NAMES[:3]:
            if len(values) != 1 or str(inst.type) != "i32":
                self.fail(f"{name} must take a jump buffer and return int")
            resume = c.fresh("setjmp_resume")
            self.load(values[0], 3)
            c.mem("ST", 28, 3, 0)
            c.mem("ST", 29, 3, 4)
            if self.owner.abi2:
                c.mem("ST", _ORIGIN, 29, self.saved_origin)  # longjmp may come from another module
            c.imm(2, ("label", resume))
            c.mem("ST", 2, 3, 8)
            c.imm(1, 0)
            c.label(resume)
            if self.owner.abi2:
                c.mem("LD", _ORIGIN, 29, self.saved_origin)
            self.store(inst)
            return
        if len(values) != 2:
            self.fail(f"{name} must take a jump buffer and a value")
        taken = c.fresh("longjmp_value")
        self.load(values[1], 1)
        self.load(values[0], 3)
        c.emit(f"BNE R1, R0, {taken}")
        c.imm(1, 1)
        c.label(taken)
        c.mem("LD", 2, 3, 8)
        c.mem("LD", 29, 3, 4)
        c.mem("LD", 28, 3, 0)
        c.emit("JR R2")

    def privilege_intrinsic(self, inst, name, values):
        """SRC32 HALT and Extension P intrinsics (sdk/cpt32/include/cpt32/cpu.h)."""
        c = self.c
        if self.owner.protected and name in _SUPERVISOR_INTRINSICS:
            self.fail(f"{name} uses a supervisor instruction and is unavailable with --protected")
        signatures = {
            "cpt32_halt": (0, "void"), "cpt32_syscall": (6, "i32"), "cpt32_mfsr": (1, "i32"),
            "cpt32_mtsr": (2, "void"), "cpt32_run_user": (2, "i32"), "cpt32_return_to_kernel": (1, "void"),
            "cpt32_jump": (3, "void"), "cpt32_ctx_resume": (1, "void"),
            "cpt32_cpu_features": (0, "i32"),
        }
        count, result = signatures[name]
        if len(values) != count or str(inst.type) != result:
            self.fail(f"{name} must take {count} arguments and return {result}; include <cpt32/cpu.h>")
        if name == "cpt32_halt":
            c.emit("HALT")
        elif name == "cpt32_syscall":
            # Number and context are immediates; arguments in R1..R4, result in R1.
            number = self.constant_operand(values[0], "syscall number", range(256))
            context = self.constant_operand(values[1], "syscall context", range(256))
            for register, value in enumerate(values[2:], start=1):
                self.load(value, register)
            c.emit(f"SYSCALL {number}, {context}")
            self.store(inst)
        elif name == "cpt32_cpu_features":
            # CPUID writes CPU_ID to R1, CPU_FEATURES to R2 and the Extension D
            # width to R3; every CPU kind
            # forwards those implicit results to the next instruction.
            c.emit("CPUID")
            c.move(1, 2)
            self.store(inst)
        elif name == "cpt32_mfsr":
            sr = self.constant_operand(values[0], "system register", _SYSTEM_REGISTERS)
            c.emit(f"MFSR R1, 0x{sr:02X}")
            self.store(inst)
        elif name == "cpt32_mtsr":
            sr = self.constant_operand(values[0], "system register", _SYSTEM_REGISTERS)
            self.load(values[1], 1)
            c.emit(f"MTSR 0x{sr:02X}, R1")
        elif name == "cpt32_jump":
            # Far jump that never returns: R1 = r1, SP = sp, FP = 0, PC = entry.
            # Loaded through R12/R1/R28 last so earlier loads cannot clobber them.
            self.load(values[0], 12)
            self.load(values[2], 2)
            self.load(values[1], 1)
            c.move(28, 2)
            c.move(29, 0)
            c.emit("JR R12")
        elif name == "cpt32_ctx_resume":
            # Leave the kernel for good: make frame current, clear the trap
            # depth and run the stub's restore path (spec_Foundation §3.3).
            self.owner.uses_ctx_resume = True
            self.load(values[0], 1)
            c.imm(2, ("label", symbol(_CTX_CURRENT)))
            c.mem("ST", 1, 2)
            c.imm(2, ("label", symbol(_CTX_DEPTH)))
            c.mem("ST", 0, 2)
            c.imm(12, ("label", _CTX_RESTORE))
            c.emit("JR R12")
        elif name == "cpt32_run_user":
            # Save the kernel SP/FP/resume PC/STATUS, then IRET into user mode
            # at entry with USP = user stack top. cpt32_return_to_kernel(code)
            # resumes here with R1 = code.
            self.owner.uses_kernel_context = True
            resume = c.fresh("user_return")
            self.load(values[0], 2)
            self.load(values[1], 3)
            c.imm(12, ("label", _KERNEL_CONTEXT))
            c.mem("ST", 28, 12, 0)
            c.mem("ST", 29, 12, 4)
            c.imm(4, ("label", resume))
            c.mem("ST", 4, 12, 8)
            c.emit("MFSR R4, STATUS")
            c.mem("ST", 4, 12, 12)
            c.emit("MTSR USP, R3")
            c.emit("MTSR EPC, R2")
            # STATUS = PU | (IE << 1): user mode keeps the kernel's IE.
            c.emit("ADDI R5, R0, 1")
            c.emit("AND R4, R4, R5")
            c.emit("ADD R4, R4, R4")
            c.emit("ADDI R4, R4, 8")
            c.emit("MTSR STATUS, R4")
            c.emit("IRET")
            c.label(resume)
            self.store(inst)
        else:  # cpt32_return_to_kernel
            self.owner.uses_kernel_context = True
            self.load(values[0], 1)
            c.imm(12, ("label", _KERNEL_CONTEXT))
            c.mem("LD", 28, 12, 0)
            c.mem("LD", 29, 12, 4)
            c.mem("LD", 4, 12, 8)
            c.emit("MTSR EPC, R4")
            # STATUS = saved IE << 1 (PU = 0): IRET resumes the kernel in S mode.
            c.mem("LD", 4, 12, 12)
            c.emit("ADDI R5, R0, 1")
            c.emit("AND R4, R4, R5")
            c.emit("ADD R4, R4, R4")
            c.emit("MTSR STATUS, R4")
            c.emit("IRET")

    def fixed_argument_count(self, text):
        """The number of named parameters of a variadic call, else None."""
        for group in self.call_groups(text)[:-1]:
            parts = split_top(group)
            if parts and parts[-1] == "...":
                return len(parts) - 1
        return None

    @staticmethod
    def call_argument_text(text):
        # The final balanced (...) group before call attributes is the argument list.
        groups = _Function.call_groups(text)
        return split_top(groups[-1]) if groups else []

    @staticmethod
    def call_groups(text):
        groups, stack, quoted, escaped = [], [], False, False
        for index, char in enumerate(text):
            if quoted:
                if escaped:
                    escaped = False
                elif char == "\\":
                    escaped = True
                elif char == '"':
                    quoted = False
            elif char == '"':
                quoted = True
            elif char == "(":
                stack.append(index)
            elif char == ")" and stack:
                start = stack.pop()
                if not stack:
                    groups.append(text[start + 1:index])
        return groups

    def byte_copy(self, length):
        # R3 source, R4 destination. Constant-sized byval copies have no helper ABI.
        c = self.c
        c.imm(5, length)
        self.memory_loop("memcpy")

    def memory_loop(self, kind):
        # R3 source/value, R4 destination, R5 length. All registers caller-saved.
        c = self.c
        done, loop = c.fresh("memory_done"), c.fresh("memory_loop")
        c.emit(f"BEQ R5, R0, {done}")
        if kind == "memmove":
            forward = c.fresh("memory_forward")
            c.emit("SLTU R6, R3, R4")
            c.emit(f"BEQ R6, R0, {forward}")
            c.emit("ADD R3, R3, R5")
            c.emit("ADD R4, R4, R5")
            backward = c.fresh("memory_backward")
            c.label(backward)
            c.add_const(3, 3, -1)
            c.add_const(4, 4, -1)
            c.mem("LDB", 1, 3)
            c.mem("STB", 1, 4)
            c.add_const(5, 5, -1)
            c.emit(f"BNE R5, R0, {backward}")
            c.emit(f"JMP {done}")
            c.label(forward)
        c.label(loop)
        if kind == "memset":
            c.mem("STB", 3, 4)
        else:
            c.mem("LDB", 1, 3)
            c.mem("STB", 1, 4)
            c.add_const(3, 3, 1)
        c.add_const(4, 4, 1)
        c.add_const(5, 5, -1)
        c.emit(f"BNE R5, R0, {loop}")
        c.label(done)

    def integer_intrinsic(self, inst, name, values):
        c, bits = self.c, _bits(inst.type)
        kind = name.split(".")[1]
        wide = bits > 32
        if kind in ("smin", "smax", "umin", "umax"):
            self.load(values[0], 1, 1 if wide else 0)
            self.load(values[1], 3, 1 if wide else 0)
            signed = kind.startswith("s")
            if wide:
                self.load(values[0], 2, 0)
                self.load(values[1], 4, 0)
                c.emit("SLTU R5, R1, R3")
                c.emit("XOR R6, R2, R4")
                c.emit("SLTU R6, R0, R6")
                c.imm(9, 1)
                c.emit("XOR R6, R6, R9")
                c.emit("AND R5, R5, R6")
                c.emit(f"{'SLT' if signed else 'SLTU'} R1, R2, R4")
                c.emit("OR R1, R1, R5")
            else:
                if signed:
                    self.signed(1, bits)
                    self.signed(3, bits)
                c.emit(f"{'SLT' if signed else 'SLTU'} R1, R1, R3")
            second, done = c.fresh("minmax_second"), c.fresh("minmax_done")
            c.emit(f"{'BEQ' if kind.endswith('min') else 'BNE'} R1, R0, {second}")
            self.copy_into(values[0], inst)
            c.emit(f"JMP {done}")
            c.label(second)
            self.copy_into(values[1], inst)
            c.label(done)
            return
        if kind in ("fshl", "fshr") and bits == 64:
            amount = values[2]
            if amount.value_kind != llvm.ValueKind.constant_int:
                self.fail("64-bit funnel shift needs a constant shift amount")
            s = amount.get_constant_value() % 64
            if kind == "fshr":
                s = (64 - s) % 64
            # fshl(A, B, s) = A << s | B >> (64 - s); words: R2/R4 high, R1/R3 low.
            self.load(values[0], 1, 1)
            self.load(values[0], 2, 0)
            self.load(values[1], 3, 1)
            self.load(values[1], 4, 0)
            if s == 0:
                c.move(5, 2 if kind == "fshl" else 4)
                c.move(6, 1 if kind == "fshl" else 3)
            else:
                def shift(op, dst, src, n):
                    c.imm(9, n)
                    c.emit(f"{op} R{dst}, R{src}, R9")
                # A << s
                if s < 32:
                    shift("SLL", 5, 2, s)
                    shift("SRL", 7, 1, 32 - s)
                    c.emit("OR R5, R5, R7")
                    shift("SLL", 6, 1, s)
                else:
                    shift("SLL", 5, 1, s - 32)
                    c.move(6, 0)
                # B >> (64 - s)
                t = 64 - s
                if t < 32:
                    shift("SRL", 7, 3, t)
                    c.emit("OR R6, R6, R7")
                    shift("SLL", 7, 4, 32 - t)
                    c.emit("OR R6, R6, R7")
                    shift("SRL", 7, 4, t)
                    c.emit("OR R5, R5, R7")
                else:
                    shift("SRL", 7, 4, t - 32)
                    c.emit("OR R6, R6, R7")
            self.store(inst, 5, 0)
            self.store(inst, 6, 1)
            return
        if kind in ("fshl", "fshr"):
            if bits != 32:
                self.fail(f"unsupported funnel shift width {bits}")
            # fshl(a, b, s) = a << s | b >> (32 - s); fshr(a, b, s) = a << (32 - s) | b >> s; s is taken mod 32.
            self.load(values[0], 1)
            self.load(values[1], 2)
            self.load(values[2], 3)
            c.imm(9, 31)
            c.emit("AND R3, R3, R9")
            zero, done = c.fresh("funnel_zero"), c.fresh("funnel_done")
            c.emit(f"BEQ R3, R0, {zero}")
            c.imm(9, 32)
            c.emit("SUB R4, R9, R3")  # 32 - s
            if kind == "fshl":
                c.emit("SLL R1, R1, R3")
                c.emit("SRL R2, R2, R4")
            else:
                c.emit("SLL R1, R1, R4")
                c.emit("SRL R2, R2, R3")
            c.emit("OR R1, R1, R2")
            c.emit(f"JMP {done}")
            c.label(zero)
            if kind == "fshr":
                c.move(1, 2)
            c.label(done)
            self.store(inst)
            return
        self.load(values[0], 1, 1 if wide else 0)
        if wide:
            self.load(values[0], 2, 0)
        if kind == "abs":
            if not wide:
                self.signed(1, bits)
            c.emit(f"SLT R3, R{2 if wide else 1}, R0")
            done = c.fresh("abs_done")
            c.emit(f"BEQ R3, R0, {done}")
            if wide:
                self.negate_pair(1, 2)
            else:
                c.emit("SUB R1, R0, R1")
            c.label(done)
            if wide:
                self.store(inst, 2, 0)
                self.store(inst, 1, 1)
            else:
                self.narrow(1, bits)
                self.store(inst)
            return
        if kind == "bswap":
            if bits not in (16, 32, 64):
                self.fail(f"unsupported bswap width {bits}")
            for output_word in range(2 if wide else 1):
                source_word = 1 - output_word if wide else 0
                self.load(values[0], 1, source_word)
                c.move(3, 0)
                n = 4 if wide else bits // 8
                for byte in range(n):
                    c.imm(9, byte * 8)
                    c.emit("SRL R4, R1, R9")
                    c.imm(9, 255)
                    c.emit("AND R4, R4, R9")
                    c.imm(9, (n - byte - 1) * 8)
                    c.emit("SLL R4, R4, R9")
                    c.emit("OR R3, R3, R4")
                self.store(inst, 3, output_word)
            return
        if kind == "bitreverse":
            if wide and bits != 64:
                self.fail(f"unsupported bitreverse width {bits}")
            for output_word in range(2 if wide else 1):
                self.load(values[0], 1, 1 - output_word if wide else 0)
                c.move(3, 0)
                c.imm(6, 32 if wide else bits)
                c.imm(9, 1)
                loop = c.fresh("bitreverse_loop")
                c.label(loop)
                c.emit("SLL R3, R3, R9")
                c.emit("AND R4, R1, R9")
                c.emit("OR R3, R3, R4")
                c.emit("SRL R1, R1, R9")
                c.add_const(6, 6, -1)
                c.emit(f"BNE R6, R0, {loop}")
                self.store(inst, 3, output_word)
            return
        if kind not in ("ctpop", "ctlz", "cttz"):
            self.fail(f"unsupported integer intrinsic @{name}")
        c.move(5, 0)
        c.imm(6, bits)
        loop, done = c.fresh("bitcount_loop"), c.fresh("bitcount_done")
        c.label(loop)
        c.imm(9, (1 << (31 if wide else bits - 1)) if kind == "ctlz" else 1)
        c.emit(f"AND R3, R{2 if wide and kind == 'ctlz' else 1}, R9")
        if kind == "ctpop":
            c.emit("ADD R5, R5, R3")
        else:
            c.emit(f"BNE R3, R0, {done}")
            c.add_const(5, 5, 1)
        if wide:
            if kind == "ctlz":
                c.imm(9, 31)
                c.emit("SRL R3, R1, R9")
                c.imm(9, 1)
                c.emit("SLL R2, R2, R9")
                c.emit("OR R2, R2, R3")
                c.emit("SLL R1, R1, R9")
            else:
                c.imm(9, 31)
                c.emit("SLL R3, R2, R9")
                c.imm(9, 1)
                c.emit("SRL R1, R1, R9")
                c.emit("OR R1, R1, R3")
                c.emit("SRL R2, R2, R9")
        else:
            c.imm(9, 1)
            c.emit(f"{'SLL' if kind == 'ctlz' else 'SRL'} R1, R1, R9")
        c.add_const(6, 6, -1)
        c.emit(f"BNE R6, R0, {loop}")
        c.label(done)
        if wide:
            self.store(inst, 0, 0)
            self.store(inst, 5, 1)
        else:
            self.store(inst, 5)

    def overflow_arithmetic(self, inst, signed, op, bits, values):
        """llvm.{s,u}{add,sub,mul}.with.overflow: { iN result, i1 overflow } for
        i1..i32 (all three) and i64 (add, sub; umul.i64 is handled before)."""
        c = self.c
        if bits == 64 and op in ("add", "sub"):
            # A = R2:R1, B = R4:R3 (high:low); result R7:R5, flag R8.
            self.load(values[0], 1, 1)
            self.load(values[0], 2, 0)
            self.load(values[1], 3, 1)
            self.load(values[1], 4, 0)
            c.imm(9, 31)
            if op == "add":
                c.emit("ADD R5, R1, R3")
                c.emit("SLTU R6, R5, R1")  # carry out of the low word
                c.emit("ADD R10, R2, R4")
                c.emit("ADD R7, R10, R6")
                if signed:
                    c.emit("XOR R8, R2, R7")
                    c.emit("XOR R6, R4, R7")
                    c.emit("AND R8, R8, R6")
                    c.emit("SRL R8, R8, R9")
                else:
                    c.emit("SLTU R8, R10, R2")
                    c.emit("SLTU R6, R7, R10")
                    c.emit("OR R8, R8, R6")
            else:
                c.emit("SUB R5, R1, R3")
                c.emit("SLTU R6, R1, R3")  # borrow from the high word
                c.emit("SUB R10, R2, R4")
                c.emit("SUB R7, R10, R6")
                if signed:
                    c.emit("XOR R8, R2, R4")
                    c.emit("XOR R6, R2, R7")
                    c.emit("AND R8, R8, R6")
                    c.emit("SRL R8, R8, R9")
                else:
                    c.emit("SLTU R8, R2, R4")
                    c.emit("SLTU R6, R10, R6")
                    c.emit("OR R8, R8, R6")
            slot = self.slots[inst]
            c.mem("ST", 7, 29, slot)
            c.mem("ST", 5, 29, slot + 4)
            c.mem("ST", 0, 29, slot + 8)
            c.mem("STB", 8, 29, slot + self.layout.offset(inst.type, 1))
            return
        if bits > 32:
            self.fail(f"unsupported LLVM intrinsic @llvm.{'s' if signed else 'u'}{op}.with.overflow.i{bits}")
        self.load(values[0], 1)
        self.load(values[1], 2)
        for reg in (1, 2):
            self.signed(reg, bits) if signed else self.narrow(reg, bits)
        c.emit({"add": "ADD", "sub": "SUB", "mul": "MUL"}[op] + " R3, R1, R2")
        # Overflow flag into R5.
        exact = bits < 32 and (op != "mul" or bits <= 16)  # the 32-bit result is the exact one
        if signed and exact:
            c.move(4, 3)
            self.signed(4, bits)
            c.emit("XOR R5, R4, R3")
            c.emit("SLTU R5, R0, R5")
        elif signed and op in ("add", "sub"):
            c.emit("XOR R4, R1, R3")
            c.emit("XOR R5, R2, R3" if op == "add" else "XOR R5, R1, R2")
            c.emit("AND R5, R4, R5")
            c.imm(9, 31)
            c.emit("SRL R5, R5, R9")
        elif signed:
            # 17..32-bit multiply: the 64-bit product must be the sign extension of the result.
            c.emit("MULH R4, R1, R2")
            c.imm(9, 31)
            c.emit("SRA R6, R3, R9")
            c.emit("XOR R5, R4, R6")
            c.emit("SLTU R5, R0, R5")
            if bits < 32:
                c.move(7, 3)
                self.signed(7, bits)
                c.emit("XOR R7, R7, R3")
                c.emit("SLTU R7, R0, R7")
                c.emit("OR R5, R5, R7")
        elif op == "sub":
            c.emit("SLTU R5, R1, R2")
        elif op == "add" and bits == 32:
            c.emit("SLTU R5, R3, R1")
        elif exact:
            c.imm(9, bits)
            c.emit("SRL R5, R3, R9")
            c.emit("SLTU R5, R0, R5")
        else:
            # Unsigned 17..32-bit multiply overflows exactly when b != 0 and a > max / b.
            c.move(5, 0)
            done = c.fresh("mul_overflow_done")
            c.emit(f"BEQ R2, R0, {done}")
            c.imm(4, (1 << bits) - 1)
            c.emit("DIVU R4, R4, R2")
            c.emit("SLTU R5, R4, R1")
            c.label(done)
        self.narrow(3, bits)
        slot = self.slots[inst]
        for offset in range(0, self.storage(inst.type), 4):
            c.mem("ST", 0, 29, slot + offset)
        c.mem("STB" if bits <= 8 else "STH" if bits <= 16 else "ST", 3, 29, slot)
        c.mem("STB", 5, 29, slot + self.layout.offset(inst.type, 1))

    def intrinsic(self, inst, name, values):
        c = self.c
        three_way = re.fullmatch(r"llvm\.([su])cmp\.i(\d+)\.i(\d+)", name)
        if three_way:
            # -1 / 0 / 1 in any result width (rustc uses i8) of i1..i32 or i64 operands.
            signed, width = three_way.group(1) == "s", int(three_way.group(3))
            compare = "SLT" if signed else "SLTU"
            if width <= 32:
                self.load(values[0], 1)
                self.load(values[1], 2)
                if width < 32:
                    for reg in (1, 2):
                        self.signed(reg, width) if signed else self.narrow(reg, width)
                c.emit(f"{compare} R3, R1, R2")
                c.emit(f"{compare} R4, R2, R1")
            elif width == 64:
                self.load(values[0], 1, 0)  # high words
                self.load(values[1], 2, 0)
                c.emit(f"{compare} R3, R1, R2")
                c.emit(f"{compare} R4, R2, R1")
                done = c.fresh("cmp64_done")
                c.emit(f"BNE R1, R2, {done}")
                self.load(values[0], 5, 1)  # equal high words: the low words decide, unsigned
                self.load(values[1], 6, 1)
                c.emit("SLTU R3, R5, R6")
                c.emit("SLTU R4, R6, R5")
                c.label(done)
            else:
                self.fail(f"unsupported LLVM intrinsic @{name}")
            c.emit("SUB R1, R4, R3")
            self.store_result(inst)
            return
        if name == "llvm.umul.with.overflow.i32":
            # a*b overflows exactly when b != 0 and a > UINT32_MAX/b.
            # Test before truncation; the aggregate's i1 occupies one byte.
            self.load(values[0], 1)
            self.load(values[1], 2)
            c.move(4, 0)
            done = c.fresh("umul_overflow_done")
            c.emit(f"BEQ R2, R0, {done}")
            c.imm(3, 0xffffffff)
            c.emit("DIVU R3, R3, R2")
            c.emit("SLTU R4, R3, R1")
            c.label(done)
            c.emit("MUL R1, R1, R2")
            self.store(inst, 1)
            c.mem("ST", 0, 29, self.slots[inst] + 4)
            c.mem("STB", 4, 29, self.slots[inst] + self.layout.offset(inst.type, 1))
            return
        if name == "llvm.umul.with.overflow.i64":
            # A = R2:R1, B = R4:R3. The product overflows 64 bits exactly when ahi and bhi are both
            # non-zero, when either cross product ahi*blo, alo*bhi reaches 2^32, or when
            # lo(ahi*blo) + lo(alo*bhi) + hi(alo*blo) carries out of the high word.
            self.load(values[0], 1, 1)
            self.load(values[0], 2, 0)
            self.load(values[1], 3, 1)
            self.load(values[1], 4, 0)

            def unsigned_high(dst, x, y, tmp):
                c.emit(f"MULH R{dst}, R{x}, R{y}")
                c.imm(9, 31)
                c.emit(f"SRA R{tmp}, R{x}, R9")
                c.emit(f"AND R{tmp}, R{tmp}, R{y}")
                c.emit(f"ADD R{dst}, R{dst}, R{tmp}")
                c.emit(f"SRA R{tmp}, R{y}, R9")
                c.emit(f"AND R{tmp}, R{tmp}, R{x}")
                c.emit(f"ADD R{dst}, R{dst}, R{tmp}")

            c.emit("SLTU R5, R0, R2")
            c.emit("SLTU R6, R0, R4")
            c.emit("AND R5, R5, R6")
            for x, y in ((2, 3), (1, 4)):
                unsigned_high(6, x, y, 7)
                c.emit("SLTU R6, R0, R6")
                c.emit("OR R5, R5, R6")
            c.emit("MUL R6, R2, R3")
            c.emit("MUL R7, R1, R4")
            c.emit("ADD R6, R6, R7")
            c.emit("SLTU R7, R6, R7")
            c.emit("OR R5, R5, R7")
            unsigned_high(7, 1, 3, 8)
            c.emit("ADD R6, R6, R7")
            c.emit("SLTU R6, R6, R7")
            c.emit("OR R5, R5, R6")
            slot = self.slots[inst]
            c.mem("ST", 0, 29, slot + 8)
            c.mem("STB", 5, 29, slot + self.layout.offset(inst.type, 1))
            unsigned_high(5, 1, 3, 6)
            c.emit("MUL R2, R2, R3")
            c.emit("MUL R4, R4, R1")
            c.emit("ADD R2, R2, R4")
            c.emit("ADD R2, R2, R5")
            c.emit("MUL R1, R1, R3")
            self.store(inst, 2, 0)
            self.store(inst, 1, 1)
            return
        overflow = re.fullmatch(r"llvm\.([su])(add|sub|mul)\.with\.overflow\.i(\d+)", name)
        if overflow:
            # rustc's overflow checks (debug builds) and checked_*/overflowing_* arithmetic.
            self.overflow_arithmetic(inst, overflow.group(1) == "s", overflow.group(2), int(overflow.group(3)), values)
            return
        if name.startswith("llvm.uadd.sat.") and _bits(inst.type) <= 32:
            bits = _bits(inst.type)
            self.load(values[0], 1)
            self.load(values[1], 3)
            self.narrow(1, bits)
            self.narrow(3, bits)
            c.emit("ADD R1, R1, R3")  # at most 33 bits only when bits == 32: detect through the carry
            maximum = (1 << bits) - 1
            done = c.fresh("uadd_sat_done")
            if bits == 32:
                self.load(values[0], 4)
                c.emit("SLTU R5, R1, R4")  # wrapped: result < first operand
            else:
                c.imm(4, maximum)
                c.emit("SLTU R5, R4, R1")  # result > max
            c.emit(f"BEQ R5, R0, {done}")
            c.imm(1, maximum)
            c.label(done)
            self.store(inst)
            return
        if name.startswith("llvm.usub.sat."):
            bits = _bits(inst.type)
            wide = bits > 32
            self.load(values[0], 1, 1 if wide else 0)
            self.load(values[1], 3, 1 if wide else 0)
            if not wide:
                self.narrow(1, bits)
                self.narrow(3, bits)
            c.emit("SLTU R6, R1, R3")  # low-word borrow
            if wide:
                self.load(values[0], 2, 0)
                self.load(values[1], 4, 0)
                # Underflow = high(a)<high(b) || (high(a)==high(b) && borrow).
                c.emit("XOR R5, R2, R4")
                c.emit("SLTU R5, R0, R5")
                c.imm(9, 1)
                c.emit("XOR R5, R5, R9")
                c.emit("AND R5, R5, R6")
                c.emit("SLTU R7, R2, R4")
                c.emit("OR R5, R5, R7")
                c.emit("SUB R2, R2, R4")
                c.emit("SUB R2, R2, R6")
            else:
                c.move(5, 6)
            c.emit("SUB R1, R1, R3")
            c.add_const(5, 5, -1)  # no underflow: all ones; underflow: zero
            c.emit("AND R1, R1, R5")
            if wide:
                c.emit("AND R2, R2, R5")
                self.store(inst, 2, 0)
                self.store(inst, 1, 1)
            else:
                self.narrow(1, bits)
                self.store(inst)
            return
        if self.owner.fpu and fp.native(inst):
            self.native_float(inst, values)
            return
        if name.startswith(("llvm.fptosi.sat.", "llvm.fptoui.sat.")):
            # rt.c saturates to 32 or 64 bits; clamp narrower results to their own range.
            signed = name.startswith("llvm.fptosi.")
            bits = _bits(inst.type)
            self.runtime_call(fp.saturating_routine(name, inst.type, values[0].type), values)
            self.clamp_saturated(bits, signed)
            self.store_result(inst)
            return
        if name.split(".")[1] in ("fabs", "copysign", "sqrt", "fma", "fmuladd"):
            self.float_intrinsic(inst, name, values)
            return
        if name.split(".")[1] in ("smin", "smax", "umin", "umax", "abs", "bswap", "bitreverse", "ctpop", "ctlz", "cttz", "fshl", "fshr"):
            self.integer_intrinsic(inst, name, values)
            return
        if name.startswith(("llvm.lifetime.", "llvm.dbg.")) or name == "llvm.experimental.noalias.scope.decl":
            # Optimisation hints only (rustc emits noalias scope declarations after inlining).
            return
        if name in ("llvm.trap", "llvm.debugtrap", "llvm.ubsantrap"):
            # Same as `unreachable`: HALT (privileged, so it faults in U mode), then never continue.
            c.emit("HALT")
            trap = c.fresh("trap")
            c.label(trap)
            c.jump(trap)
            return
        if name.startswith("llvm.stacksave"):
            self.store(inst, 28)
            return
        if name.startswith("llvm.stackrestore"):
            self.load(values[0], 28)
            return
        memory = next((kind for kind in ("memcpy", "memmove", "memset") if name.startswith("llvm." + kind + ".")), None)
        if memory:
            if ".atomic." in name:
                self.fail("atomic memory intrinsics are unsupported")
            self.load(values[0], 4)
            self.load(values[1], 3)
            if _bits(values[2].type) > 32:
                # SRC32 pointers and object sizes are 32-bit; an i64 length must be known to fit.
                if values[2].value_kind != llvm.ValueKind.constant_int or values[2].get_constant_value() > 0xFFFFFFFF:
                    self.fail("memory intrinsic i64 length must be a constant fitting 32 bits")
                self.load(values[2], 5, 1)
            else:
                self.load(values[2], 5)
            self.memory_loop(memory)
            return
        if name.startswith("llvm.va_start."):
            if not self.variadic:
                self.fail("va_start in a function that is not variadic")
            self.load(values[0], 3)
            c.add_const(1, 29, 8 + self.fixed_bytes)
            c.mem("ST", 1, 3)
            return
        if name.startswith("llvm.va_end."):
            return
        if name.startswith("llvm.va_copy."):
            self.load(values[1], 3)
            c.mem("LD", 1, 3)
            self.load(values[0], 3)
            c.mem("ST", 1, 3)
            return
        if name.startswith("llvm.ptrmask."):
            self.load(values[0], 1)
            self.load(values[1], 2)
            c.emit("AND R1, R1, R2")
            self.store(inst)
            return
        if name == "llvm.get.rounding":
            c.imm(1, 1)  # FLT_ROUNDS: to nearest, the only mode SoftFloat here uses
            self.store(inst)
            return
        if name == "llvm.set.rounding":
            return
        if name.startswith("llvm.expect."):
            self.copy_into(values[0], inst)
            return
        if name.startswith("llvm.is.constant."):
            # Left after optimisation means "not known to be constant" (as in LLVM's codegen).
            c.move(1, 0)
            self.store(inst)
            return
        if name.startswith("llvm.assume"):
            # assume has no runtime side effect; invalid assumptions already imply UB.
            return
        self.fail(f"unsupported LLVM intrinsic @{name}")


class _Module:
    def __init__(self, module, origin, stack_top, entry, protected=False, data_origin=None,
                 pic=False, imports=None, exit_syscall=0, page_align=False, prunable=None,
                 zero_last=False, abi=1, exports=(), fpu=False, dispatch_width=0):
        self.abi2 = abi == 2
        self.fpu = fpu
        self.exports = list(exports)
        # Call ABI 2: what needs a descriptor or an import word, in order of use.
        self.descriptors, self.used_imports, self.weak_imports, self.weak_null = {}, {}, set(), set()
        self.module = module
        self.page_align = page_align
        self.layout = Layout(module)
        self.image = DataImage(module, skip=abi2.SPECIAL_GLOBALS if self.abi2 else ())
        self.zero_last = zero_last
        self.code = _Code(origin, pic, relocatable=self.abi2, dispatch_width=dispatch_width)
        self.view = ModuleView(module)
        self.definitions = self.view.definitions
        # Runtime-library functions (the driver names them) are emitted only
        # when something reaches them; everything else always is.
        self.live = self.reachable(prunable) if prunable else self.definitions
        self.origin, self.stack_top, self.entry = origin, stack_top, entry
        self.protected = protected
        self.data_origin = data_origin
        self.pic = pic
        # name -> "function" or "object": symbols bound through 8-byte
        # import descriptors (doc/spec_WAX_v3.md §4.3), in slot order.
        self.imports = dict(imports or {})
        if self.abi2:
            for value in list(module.functions) + list(module.global_variables):
                if value.is_declaration and value.linkage.name == "external_weak":
                    (self.weak_imports if value.name in self.imports else self.weak_null).add(value.name)
        self.exit_syscall = exit_syscall
        self.slots = {}
        self.extents = {}
        self.uses_kernel_context = False
        self.uses_ctx_resume = False
        self.data_start = None
        self.probe = 0  # also emit the image linked this much higher
        self.moved_assembly = None
        self.stack_line = None

    def reachable(self, prunable):
        reference = re.compile(r'@([-a-zA-Z$._0-9]+)')
        roots = [name for name in self.definitions if name not in prunable]
        roots += [m for g in self.module.global_variables for m in reference.findall(str(g))]
        live, pending = {}, roots
        while pending:
            name = pending.pop()
            function = self.definitions.get(name)
            if function is None or name in live:
                continue
            live[name] = function
            pending.extend(reference.findall(function.full_text()))
            for block in function.blocks:
                for inst in block.instructions:
                    if not (self.fpu and fp.native(inst)):
                        pending.extend(fp.instruction_routines(inst))
        return {name: self.definitions[name] for name in self.definitions if name in live}

    def need_descriptor(self, name):
        self.descriptors.setdefault(name, True)

    def need_import(self, name):
        self.used_imports.setdefault(name, True)

    def need_references(self, text):
        for name in abi2.references(text):
            if name in self.definitions:
                self.need_descriptor(name)
            elif name in self.imports:
                self.need_import(name)

    def slot_label(self, name):
        return "__llvm_src32_import_" + symbol(name)

    def check_kernel_trap(self, kernel_trap):
        arguments = list(kernel_trap.arguments)
        result = kernel_trap.global_value_type.get_function_return()
        if len(arguments) != 1 or not arguments[0].type.is_pointer or not result.is_pointer:
            raise CompileError("trap handler must have signature "
                               "cpt32_ctx_frame *kernel_trap(cpt32_ctx_frame *)")
        for handler in ("irqc_dispatch", "syscall_dispatch"):
            if handler in self.definitions:
                raise CompileError(f"kernel_trap owns every CPU vector and cannot be combined with {handler}")
        panic = self.definitions.get("kernel_panic")
        if (panic is None or len(list(panic.arguments)) != 2
                or str(panic.global_value_type.get_function_return()) != "void"
                or any(str(a.type) != "i32" for a in panic.arguments)):
            raise CompileError("kernel_trap requires void kernel_panic(uint32_t cause, uint32_t epc)")
        for value in self.module.global_variables:
            if value.name in (_CTX_CURRENT, _CTX_DEPTH) and not value.is_declaration:
                raise CompileError(f"@{value.name} is provided by the kernel_trap stub; declare it extern")

    def emit_ctx_stub(self):
        """Save the trapped context into *cpt32_ctx_current, call kernel_trap on
        a fresh kernel stack and resume the frame it returns (spec_Foundation §3.3)."""
        c = self.code
        panic, from_s, saved = c.fresh("ctx_panic"), c.fresh("ctx_from_s"), c.fresh("ctx_saved")
        to_s, registers = c.fresh("ctx_to_s"), c.fresh("ctx_registers")
        c.label("__llvm_src32_ctx_entry")
        # The S-bank R28 is valid here: the kernel stack top after a user
        # trap, or the interrupted S stack. Two words below it are scratch.
        c.add_const(28, 28, -8)
        c.mem("ST", 1, 28, 0)
        c.mem("ST", 2, 28, 4)
        c.imm(1, ("label", symbol(_CTX_DEPTH)))
        c.mem("LD", 2, 1)
        c.emit(f"BNE R2, R0, {panic}")
        c.imm(1, ("label", symbol(_CTX_CURRENT)))
        c.mem("LD", 1, 1)
        for register in list(range(3, 28)) + [31]:
            c.mem("ST", register, 1, register * 4)
        for register in (1, 2):
            c.mem("LD", 2, 28, (register - 1) * 4)
            c.mem("ST", 2, 1, register * 4)
        c.add_const(28, 28, 8)
        for sr, offset in (("CAUSE", 0), ("EPC", _CTX_EPC), ("STATUS", _CTX_STATUS)):
            c.emit(f"MFSR R2, {sr}")
            c.mem("ST", 2, 1, offset)
        c.emit("ADDI R3, R0, 8")  # STATUS.PU: trapped from user mode
        c.emit("AND R3, R2, R3")
        c.emit(f"BEQ R3, R0, {from_s}")
        for sr, register in (("USP", 28), ("UFP", 29), ("UGP", 30)):
            c.emit(f"MFSR R2, {sr}")
            c.mem("ST", 2, 1, register * 4)
        c.emit(f"JMP {saved}")
        c.label(from_s)
        for register in (28, 29, 30):
            c.mem("ST", register, 1, register * 4)
        c.label(saved)
        c.imm(2, ("label", symbol(_CTX_DEPTH)))
        c.emit("ADDI R3, R0, 1")
        c.mem("ST", 3, 2)
        c.imm(28, self.stack_top)
        c.move(29, 0)
        c.add_const(28, 28, -8)
        c.mem("ST", 1, 28)  # argument 0: the saved frame
        c.imm(12, ("label", symbol("kernel_trap")))
        c.emit("JALR R12")
        c.imm(2, ("label", symbol(_CTX_CURRENT)))
        c.mem("ST", 1, 2)
        c.imm(2, ("label", symbol(_CTX_DEPTH)))
        c.mem("ST", 0, 2)
        # Resume the frame in R1. cpt32_ctx_resume enters here too.
        c.label(_CTX_RESTORE)
        c.mem("LD", 2, 1, _CTX_EPC)
        c.emit("MTSR EPC, R2")
        c.mem("LD", 2, 1, _CTX_STATUS)
        c.emit(f"ADDI R3, R0, {_STATUS_RESTORED}")
        c.emit("AND R2, R2, R3")
        c.emit("MTSR STATUS, R2")
        c.emit("ADDI R3, R0, 8")
        c.emit("AND R3, R2, R3")
        c.emit(f"BEQ R3, R0, {to_s}")
        for sr, register in (("USP", 28), ("UFP", 29), ("UGP", 30)):
            c.mem("LD", 2, 1, register * 4)
            c.emit(f"MTSR {sr}, R2")
        c.imm(28, self.stack_top)  # S-bank SP for the next trap from user mode
        c.emit(f"JMP {registers}")
        c.label(to_s)
        # Resuming S code (the idle thread): R30 keeps the stub address.
        c.mem("LD", 28, 1, 28 * 4)
        c.mem("LD", 29, 1, 29 * 4)
        c.label(registers)
        for register in list(range(2, 28)) + [31]:
            c.mem("LD", register, 1, register * 4)
        c.mem("LD", 1, 1, 4)
        c.emit("IRET")
        # A trap while the kernel runs: keep the current frame and panic.
        c.label(panic)
        c.emit("MFSR R1, CAUSE")
        c.emit("MFSR R2, EPC")
        c.add_const(28, 28, -8)
        c.mem("ST", 1, 28, 0)
        c.mem("ST", 2, 28, 4)
        c.imm(12, ("label", symbol("kernel_panic")))
        c.emit("JALR R12")
        stop = c.fresh("ctx_panic_stop")
        c.label(stop)
        c.emit("HALT")
        c.emit(f"JMP {stop}")

    def compile(self):
        c = self.code
        for name in _INTRINSICS:
            if name in self.definitions:
                raise CompileError(f"function @{name} is reserved for a compiler intrinsic")
        syscall_dispatch = self.definitions.get("syscall_dispatch")
        if syscall_dispatch is not None:
            arguments = list(syscall_dispatch.arguments)
            if (len(arguments) != 1 or not arguments[0].type.is_pointer
                    or str(syscall_dispatch.global_value_type.get_function_return()) != "void"):
                raise CompileError("SYSCALL dispatcher must have signature void syscall_dispatch(cpt32_trap_frame *)")
        kernel_trap = self.definitions.get("kernel_trap")
        if kernel_trap is not None:
            self.check_kernel_trap(kernel_trap)
        if self.protected:
            for handler in ("irqc_dispatch", "syscall_dispatch", "kernel_trap"):
                if handler in self.definitions:
                    raise CompileError(f"{handler} installs CPU vectors and needs supervisor mode; "
                                       "it is unavailable with --protected")
        for name, kind in self.imports.items():
            if name in self.definitions or any(g.name == name and not g.is_declaration
                                               for g in self.module.global_variables):
                raise CompileError(f"@{name} is both defined and imported")
            if (kind == "function" and name != _RUNTIME_START
                    and not any(f.name == name for f in self.module.functions)):
                raise CompileError(f"imported function @{name} is not declared")
        if self.abi2:
            return self.compile_abi2()
        if self.entry is None:
            # A library (WAL) has no startup code or process entry.
            self.emit_functions()
            return self.finish()
        if self.entry not in self.definitions:
            raise CompileError(f"entry function @{self.entry} is not defined")
        entry = self.definitions[self.entry]
        entry_arguments = list(entry.arguments)
        if len(entry_arguments) > 2 or any(str(argument.type) != "i32" for argument in entry_arguments):
            raise CompileError("freestanding entry takes no arguments or up to two uint32_t "
                               "(R1 and R2 at entry), e.g. int main(void)")
        result = entry.global_value_type.get_function_return()
        if str(result) not in ("void", "i32"):
            raise CompileError("freestanding entry must return i32 or void")
        c.label("__llvm_src32_start")
        with c.unscheduled():  # relink() rewrites this pair by line number
            self.stack_line = len(c.lines)
            c.imm(28, self.stack_top)
        c.move(29, 0)
        if entry_arguments:
            # A loader's R1/R2 hand-off (e.g. Foundation stage1) becomes the
            # entry's arguments, stored before anything else uses them.
            c.add_const(28, 28, -8)
            c.mem("ST", 1, 28, 0)
            c.mem("ST", 2, 28, 4)
        if self.data_origin is not None:
            # ROM layout: copy initialized writable data to RAM, clear the rest.
            copy, copied = c.fresh("data_copy"), c.fresh("data_copied")
            clear, cleared = c.fresh("bss_clear"), c.fresh("bss_cleared")
            c.imm(10, ("image", "load_base"))
            c.imm(11, self.data_origin)
            c.imm(12, ("image", "writable_copy_end"))
            c.label(copy)
            c.emit(f"BEQ R11, R12, {copied}")
            c.mem("LD", 13, 10)
            c.mem("ST", 13, 11)
            c.emit("ADDI R10, R10, 4")
            c.emit("ADDI R11, R11, 4")
            c.emit(f"JMP {copy}")
            c.label(copied)
            c.imm(12, ("image", "writable_end"))
            c.label(clear)
            c.emit(f"BEQ R11, R12, {cleared}")
            c.mem("ST", 0, 11)
            c.emit("ADDI R11, R11, 4")
            c.emit(f"JMP {clear}")
            c.label(cleared)
        irq_dispatch = self.definitions.get("irqc_dispatch")
        if irq_dispatch is not None:
            if list(irq_dispatch.arguments) or str(irq_dispatch.global_value_type.get_function_return()) != "void":
                raise CompileError("IRQ dispatcher must have signature void irqc_dispatch(void)")
            # Vector slots execute one instruction. R30 is reserved as their
            # indirect branch target; ordinary lowering never uses this register.
            c.imm(11, 0xFFFF0044)
            c.mem("STH", 0, 11)
            c.imm(30, ("label", "__llvm_src32_irq_entry" if syscall_dispatch is None
                       else "__llvm_src32_trap_entry"))
            c.imm(11, 0xFFFF0100)
            c.imm(10, (0x0B << 26) | (30 << 21))  # JR R30
            for line in range(16):
                c.mem("ST", 10, 11, line * 4)
        if syscall_dispatch is not None:
            # The SYSCALL slot executes one instruction too (JR R30). With an
            # IRQ dispatcher R30 already names the entry both share.
            if irq_dispatch is None:
                c.imm(30, ("label", "__llvm_src32_syscall_entry"))
            c.imm(11, 0xFFFF000C)
            c.imm(10, (0x0B << 26) | (30 << 21))  # JR R30
            c.mem("ST", 10, 11)
        if kernel_trap is not None:
            # Every trap enters the stub: all slots run JR R30, and the S-bank
            # R30 keeps the stub address. Device IRQs start masked.
            c.imm(11, 0xFFFF0044)
            c.mem("STH", 0, 11)
            c.imm(30, ("label", "__llvm_src32_ctx_entry"))
            c.imm(11, 0xFFFF0100)
            c.imm(10, (0x0B << 26) | (30 << 21))  # JR R30
            for line in range(16):
                c.mem("ST", 10, 11, line * 4)
            c.imm(11, 0xFFFF0000)
            for vector in (0x04, 0x08, 0x0C):
                c.mem("ST", 10, 11, vector)
        c.imm(12, ("label", symbol(self.entry)))
        c.emit("JALR R12")
        if self.protected:
            # User mode cannot HALT: report main's result in R1 with the
            # loading OS's exit call (SYSCALL 0 unless the OS says otherwise).
            c.emit(f"SYSCALL {self.exit_syscall}")
        else:
            c.emit("HALT")
        stop = c.fresh("stop")
        c.label(stop)
        c.jump(stop)
        if irq_dispatch is not None and syscall_dispatch is not None:
            # CAUSE bit 31 tells SYSCALL from an IRQ. Both entries expect every
            # register as the trap left it.
            from_syscall = c.fresh("trap_syscall")
            c.label("__llvm_src32_trap_entry")
            c.add_const(28, 28, -8)
            c.mem("ST", 1, 28)
            c.emit("MFSR R1, CAUSE")
            c.emit("SLT R1, R1, R0")
            c.emit(f"BNE R1, R0, {from_syscall}")
            c.mem("LD", 1, 28)
            c.add_const(28, 28, 8)
            c.emit("JMP __llvm_src32_irq_entry")
            c.label(from_syscall)
            c.mem("LD", 1, 28)
            c.add_const(28, 28, 8)
            c.emit("JMP __llvm_src32_syscall_entry")
        if irq_dispatch is not None:
            c.label("__llvm_src32_irq_entry")
            # Preserve all interrupted registers, with an 8-byte-aligned frame.
            c.add_const(28, 28, -128)
            for register in range(1, 32):
                if register != 28:
                    c.mem("ST", register, 28, (register - 1) * 4)
            c.imm(12, ("label", symbol("irqc_dispatch")))
            c.emit("JALR R12")
            for register in range(1, 32):
                if register != 28:
                    c.mem("LD", register, 28, (register - 1) * 4)
            c.add_const(28, 28, 128)
            c.emit("IRET")
        if syscall_dispatch is not None:
            # R28 is the supervisor bank here even for a SYSCALL from user mode.
            c.label("__llvm_src32_syscall_entry")
            c.add_const(28, 28, -(_TRAP_FRAME + 8))
            for register in range(1, 32):
                if register != 28:
                    c.mem("ST", register, 28, 8 + register * 4)
            c.mem("ST", 0, 28, 8 + 28 * 4)
            c.emit("MFSR R1, CAUSE")
            c.mem("ST", 1, 28, 8)
            c.add_const(1, 28, 8)
            c.mem("ST", 1, 28, 0)  # argument 0: frame pointer
            c.imm(12, ("label", symbol("syscall_dispatch")))
            c.emit("JALR R12")
            for register in range(1, 32):
                if register != 28:
                    c.mem("LD", register, 28, 8 + register * 4)
            c.add_const(28, 28, _TRAP_FRAME + 8)
            c.emit("IRET")
        if kernel_trap is not None:
            self.emit_ctx_stub()
        self.emit_functions()
        if self.uses_kernel_context:
            # Saved kernel SP, FP, resume PC and STATUS for cpt32_run_user.
            c.label(_KERNEL_CONTEXT)
            for _ in range(4):
                c.emit(".DWORD 0")
        functions = {name: c.labels[symbol(name)] for name in self.live}
        if kernel_trap is not None:
            # The stub's globals; C reaches them through extern declarations.
            # The depth starts at 1 so a trap before cpt32_ctx_resume panics.
            for name, initial in ((_CTX_CURRENT, 0), (_CTX_DEPTH, 1)):
                c.label(symbol(name))
                c.emit(f".DWORD {initial}")
                functions[name] = c.labels[symbol(name)]
        elif self.uses_ctx_resume:
            raise CompileError("cpt32_ctx_resume requires a kernel_trap definition")
        return self.finish(functions)

    def compile_abi2(self):
        for handler in ("irqc_dispatch", "syscall_dispatch", "kernel_trap"):
            if handler in self.definitions:
                raise CompileError(f"{handler} needs supervisor mode; WAX v4 images are user programs")
        if self.entry is not None:
            if self.entry not in self.definitions:
                raise CompileError(f"entry function @{self.entry} is not defined")
            entry = self.definitions[self.entry]
            arguments = [str(a.type) for a in entry.arguments]
            if arguments not in ([], ["i32"], ["ptr"]):
                raise CompileError("a WAX v4 entry takes no arguments or the startup information pointer")
            if str(entry.global_value_type.get_function_return()) not in ("void", "i32"):
                raise CompileError("freestanding entry must return i32 or void")
            self.emit_start2()
        self.emit_functions()
        self.info2 = {}
        return abi2.finish(self, self.info2)

    def emit_start2(self):
        """The WAX v4 entry (spec_WAX_v4.md §9, §11.3): USP, R30 and R1 = the
        startup information are set by the OS. Runs INIT, main and FINI."""
        c = self.code
        c.label("__llvm_src32_start")
        c.move(29, 0)
        # [0..7] outgoing arguments, 8 startup information, 12 main's result,
        # 16 list position, 20 R30.
        c.add_const(28, 28, -24)
        c.mem("ST", 1, 28, 8)
        hook = _RUNTIME_START in self.imports or _RUNTIME_START in self.definitions
        if hook:
            # exit() in the runtime library runs FINI too.
            c.mem("ST", 1, 28, 0)
            if _RUNTIME_START in self.imports:
                self.need_import(_RUNTIME_START)
                c.imm(12, ("got", _RUNTIME_START))
                c.mem("ST", _ORIGIN, 28, 20)
                c.mem("LD", 11, 12, 4)
                c.mem("LD", 12, 12)
                c.move(_ORIGIN, 11)
                c.emit("JALR R12")
                c.mem("LD", _ORIGIN, 28, 20)
            else:
                c.pseudo("call", None, symbol(_RUNTIME_START))
        self.emit_function_list(4)  # init
        c.mem("LD", 1, 28, 8)
        c.mem("ST", 1, 28, 0)
        c.mem("ST", 0, 28, 4)
        c.pseudo("call", None, symbol(self.entry))
        c.mem("ST", 1, 28, 12)
        self.emit_function_list(12)  # fini (exit() goes through the runtime hook)
        c.mem("LD", 1, 28, 12)
        c.emit(f"SYSCALL {self.exit_syscall}")
        stop = c.fresh("stop")
        c.label(stop)
        c.jump(stop)

    def emit_function_list(self, offset):
        """Calls each function of the (count, array) pair at offset in the
        startup information."""
        c = self.code
        loop, done = c.fresh("list_loop"), c.fresh("list_done")
        c.mem("ST", 0, 28, 16)
        c.label(loop)
        c.mem("LD", 1, 28, 8)
        c.mem("LD", 2, 1, offset)  # count
        c.mem("LD", 3, 28, 16)
        c.emit(f"BEQ R2, R3, {done}")
        c.mem("LD", 2, 1, offset + 4)  # array of function pointers
        c.emit("ADD R4, R3, R3")
        c.emit("ADD R4, R4, R4")
        c.emit("ADD R2, R2, R4")
        c.emit("ADDI R3, R3, 1")
        c.mem("ST", 3, 28, 16)
        c.mem("LD", 12, 2)
        c.mem("ST", _ORIGIN, 28, 20)
        c.mem("LD", 11, 12, 4)
        c.mem("LD", 12, 12)
        c.move(_ORIGIN, 11)
        c.emit("JALR R12")
        c.mem("LD", _ORIGIN, 28, 20)
        c.jump(loop)
        c.label(done)

    def emit_functions(self):
        for function in self.live.values():
            linkage = function.linkage.name
            if linkage not in ("external", "internal", "private"):
                raise CompileError(f"function @{function.name}: unsupported linkage {linkage}")
            _Function(self, function).emit()

    def finish(self, functions=None):
        """Place static data and import slots after the code, then resolve."""
        c = self.code
        if functions is None:
            functions = {name: c.labels[symbol(name)] for name in self.live}
        # With page_align the writable data starts on a 4 KiB boundary, so a
        # paged address space (Extension V) can give code and data different
        # permissions.
        base = _round(c.pc, 4096 if self.page_align else 8)
        self.data_start = base
        if self.zero_last:
            self.image.zero_data_last()
        self.image.assign(base, functions, self.data_origin)
        # Import descriptors: 8 zero bytes each, in RW data after the globals.
        slot = _round(self.image.image_end, 8)
        for name in self.imports:
            self.slots[name] = slot
            c.labels[self.slot_label(name)] = slot
            slot += 8
        self.image_end = slot if self.imports else self.image.image_end
        if self.entry is not None and self.origin < self.stack_top <= self.image_end:
            raise CompileError("initial stack top overlaps the generated code/data image")
        if self.data_origin is not None and self.data_origin < self.stack_top <= self.image.writable_end:
            raise CompileError("initial stack top overlaps the writable data area")
        moved = self.pic_probe(functions, base) if self.pic else None
        c.resolve(self.image, moved)
        assembly = self.assembly(c.lines, functions, base)
        if self.probe:
            self.moved_assembly = self.relink(functions, base)
        return assembly

    def assembly(self, code, functions, base, shift=0):
        """The resolved code followed by the static data and import slots."""
        lines = code + self.image.emit(functions, base, self.data_origin)
        if self.imports:
            lines.append(f".ORG 0x{self.slots[next(iter(self.imports))] + shift:08X}")
            lines.extend("    .DWORD 0" for _ in range(2 * len(self.imports)))
        return "\n".join(lines) + "\n"

    def relink(self, functions, base):
        """The same program with origin and stack top `probe` bytes higher, as a
        second compilation would emit it, from the code already generated. The
        driver compares the two images to find the words that hold addresses."""
        c, image, probe = self.code, self.image, self.probe
        # Every address is a fixup except the origin and the startup stack top,
        # which must keep their LDIH/LDIL form for the line count to agree.
        stack_top = self.stack_top + probe
        if self.pic or self.data_origin is not None or self.stack_top <= 32767 or stack_top > 0xFFFFFFF8:
            raise CompileError("cannot relink this image at another origin")
        lines, labels = list(c.lines), c.labels
        lines[0] = f".ORG 0x{self.origin + probe:08X}"
        if self.stack_line is not None:
            lines[self.stack_line] = f"    LDIH R28, 0x{stack_top >> 16:04X}"
            lines[self.stack_line + 1] = f"    LDIL R28, 0x{stack_top & 65535:04X}"
        moved = {name: address + probe for name, address in functions.items()}
        symbols = dict(image.symbols)
        c.labels = {name: address + probe for name, address in labels.items()}
        try:
            image.assign(base + probe, moved, self.data_origin)
            for fix in c.fixups:
                value = c.value(fix, image)
                lines[fix.line] = f"    LDIH R{fix.register}, 0x{value >> 16:04X}"
                lines[fix.line + 1] = f"    LDIL R{fix.register}, 0x{value & 65535:04X}"
            return self.assembly(lines, moved, base + probe, probe)
        finally:
            c.labels = labels
            image.assign(base, functions, self.data_origin)
            assert image.symbols == symbols

    def pic_probe(self, functions, base):
        """Resolve everything again with the image moved by _PIC_PROBE.

        Returns the moved value of each code fixup. A WAL has no load-time
        relocation (doc/spec_WAX_v3.md §1), so static data that changes with
        the origin, i.e. holds an address, is rejected."""
        c, image = self.code, self.image
        still = {item.name: image.constant(item.typ, item.initializer) for item in image.globals}
        labels = c.labels
        c.labels = {name: address + _PIC_PROBE for name, address in labels.items()}
        try:
            image.assign(base + _PIC_PROBE, {n: a + _PIC_PROBE for n, a in functions.items()},
                         self.data_origin)
            for item in image.globals:
                if image.constant(item.typ, item.initializer) != still[item.name]:
                    raise CompileError(
                        f"global @{item.name}: a library's static data cannot hold addresses "
                        "(WAX v3 has no load-time relocation); compute them at run time")
            moved = [c.value(fix, image) for fix in c.fixups]
        finally:
            c.labels = labels
            image.assign(base, functions, self.data_origin)
        return moved


def compile_module(module, *, origin=0, stack_top=0x00100000, entry="main", protected=False, info=None,
                   data_origin=None, pic=False, imports=None, exit_syscall=0, page_align=False,
                   prunable=None, zero_last=False, probe=0, abi=1, exports=(), fpu=False, dispatch_width=0):
    """Lower an official llvmlite ModuleRef into standalone SRC32 assembly.

    The module is verified by LLVM, keeps its big-endian 32-bit target layout,
    and must contain all referenced external definitions. Unsupported semantics
    produce CompileError with the function, block, and instruction context.
    `protected` emits a user-mode program (Extension P): startup exits with
    SYSCALL 0 and supervisor intrinsics are rejected. When `info` is a dict
    it receives `data_start`, the first address after code.
    `data_origin` builds a ROM image: writable globals live in RAM at that
    address and startup copies their initial values from a load image placed
    after the read-only data, then clears the zero-initialized tail.

    WAX v3 call ABI 1 (doc/spec_WAX_v3.md §6): `imports` maps the names of
    declared functions/objects to "function"/"object"; each gets an 8-byte
    descriptor slot after the static data (`info["slots"]`), and calls go
    through it with R30 set to the provider's origin. `pic` emits a library:
    origin must be 0, every address is formed from R30, and `entry=None`
    leaves out the startup code. `exit_syscall` is the SYSCALL number the
    protected startup code uses to exit. `page_align` starts the data on a 4 KiB
    boundary (code R/X and data R/W then never share a page). `info` also receives `extents`
    (function name -> [start, end)) and `symbols` (global name -> address).
    `fpu` lowers binary32 operations to Extension F instructions.
    A `dispatch_width` of 2 or more schedules the code for Extension D with
    that many execution units and inserts `DIS` (sched.py).
    `prunable` names runtime-library functions that are emitted only when
    reachable from other code (including the routines fp instructions call).
    A nonzero `probe` also stores in `info["moved_assembly"]` the assembly of
    the program linked with origin and stack top that much higher (--pie).
    """
    if not 0 <= origin <= 0xFFFFFFFC or origin % 4:
        raise CompileError("origin must be a word-aligned 32-bit address")
    if not 8 <= stack_top <= 0xFFFFFFF8 or stack_top % 8:
        raise CompileError("stack top must be an 8-byte-aligned 32-bit address")
    if abi not in (1, 2):
        raise CompileError("unsupported call ABI")
    if abi == 2 and (origin or pic or data_origin is not None or not protected or probe):
        raise CompileError("call ABI 2 images are position independent user programs and libraries")
    if pic and (origin or data_origin is not None or not protected):
        raise CompileError("position-independent code needs origin 0, a protected program "
                           "and no ROM data origin")
    if data_origin is not None:
        if not 0 <= data_origin <= 0xFFFFFFF8 or data_origin % 8:
            raise CompileError("data origin must be an 8-byte-aligned 32-bit address")
        if protected:
            raise CompileError("data origin (ROM layout) cannot be combined with a protected program")
    try:
        module.verify()
    except RuntimeError as exc:
        raise CompileError(f"LLVM verification failed: {exc}") from exc
    try:
        compiled = _Module(module, origin, stack_top, entry, protected, data_origin, pic, imports,
                           exit_syscall, page_align, prunable, zero_last, abi, exports, fpu=fpu,
                           dispatch_width=dispatch_width)
        compiled.probe = probe
        assembly = compiled.compile()
        if abi == 2:
            if info is not None:
                info.update(compiled.info2)
            return assembly
        if info is not None:
            info["data_start"] = compiled.data_start
            info["extents"] = compiled.extents
            info["slots"] = compiled.slots
            info["symbols"] = dict(compiled.image.symbols)
            info["image_end"] = compiled.image_end
            info["moved_assembly"] = compiled.moved_assembly
        return assembly
    except CompileError:
        raise
    except (ValueError, TypeError, KeyError, IndexError, RuntimeError) as exc:
        raise CompileError(f"cannot lower LLVM module: {exc}") from exc
