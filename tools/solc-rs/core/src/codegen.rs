//! `tools/solc/sol_compiler.py`: stack instructions to SRC32 assembly.

use alloc::collections::{BTreeMap, BTreeSet};
use alloc::string::{String, ToString};
use alloc::vec::Vec;

use crate::asm::Assembler;
use crate::front::{Instruction, Op, Program, STACK_SIZE_BYTES, compile_program};
use crate::{Compiled, Files, Options, Result, stack};

const ENTRY_LABEL: &str = "__solc_entry";
const CODE_END_LABEL: &str = "__solc_code_end";
/// Foundation user slots (doc/spec_Foundation.md section 5.2).
const FOUNDATION_SLOTS: [(u32, u32); 7] = [
    (0x0040_0000, 0x0048_0000),
    (0x0048_0000, 0x0050_0000),
    (0x0050_0000, 0x0058_0000),
    (0x0058_0000, 0x0060_0000),
    (0x0060_0000, 0x0080_0000),
    (0x0080_0000, 0x00C0_0000),
    (0x00C0_0000, 0x0100_0000),
];
const FOUNDATION_ORIGIN: u32 = 0x0080_0000;
const SYSCALL_PROC_EXIT: u32 = 0x11;
/// R1..R12 cache the top of the data stack.
const CACHE_SIZE: usize = 12;
const SHORT_MODE_SWITCH_COST: i32 = 2;

macro_rules! emit {
    ($out:expr, $($arg:tt)*) => { $out.lines.push(alloc::format!($($arg)*)) };
}

fn format_imm(value: u32) -> String {
    if value >= 0x8000_0000 {
        alloc::format!("0x{value:08X}")
    } else {
        alloc::format!("0x{value:x}")
    }
}

/// Whether short mode costs fewer cycles for each instruction.
fn plan_short_mode(instructions: &[Instruction], enabled: bool) -> Vec<bool> {
    // (short weight, normal weight); `None` is a barrier.
    fn weights(inst: &Instruction) -> Option<(i32, i32)> {
        Some(match inst.op {
            Op::Push if (0..=0xFF).contains(&inst.int()) => (1, 3),
            Op::Push => (3, 3),
            Op::Dup | Op::Over => (1, 2),
            Op::Drop => (0, 0),
            Op::Swap | Op::Nip => (2, 3),
            Op::Rot => (3, 6),
            Op::Tuck => (3, 5),
            Op::Add | Op::Sub | Op::Mul | Op::Div | Op::Mod | Op::And | Op::Or | Op::Xor
            | Op::Shl | Op::Shr | Op::Not => (3, 4),
            Op::Neg => (1, 2),
            Op::Ld | Op::St | Op::Ldb | Op::Ldh | Op::Stb | Op::Sth => (2, 3),
            Op::Eq | Op::Neq | Op::Lt | Op::Gt => (4, 5),
            Op::Le | Op::Ge => (5, 6),
            Op::Sgn => (2, 4),
            Op::StackSize => (3, 3),
            Op::Arg | Op::ArgAddr | Op::LocalAddr => (1, 1),
            Op::Call | Op::Ret | Op::Retn | Op::Jmp | Op::Jz | Op::Jnz | Op::Halt | Op::Asm => {
                return None;
            }
        })
    }
    let mut plan = alloc::vec![false; instructions.len()];
    if !enabled {
        return plan;
    }
    let mut i = 0;
    while i < instructions.len() {
        let mut j = i;
        let mut saving = 0;
        while let Some((short, normal)) = instructions.get(j).and_then(weights) {
            saving += normal - short;
            j += 1;
        }
        if saving > SHORT_MODE_SWITCH_COST {
            plan[i..j].fill(true);
        }
        i = if j > i { j } else { i + 1 };
    }
    plan
}

/// The output lines and the register cache of the data stack.
struct Emitter {
    lines: Vec<String>,
    /// Short mode may be used for register moves.
    short: bool,
    depth: usize,
    head: usize,
}

impl Emitter {
    fn line(&mut self, text: &str) {
        self.lines.push(text.to_string());
    }

    /// LDIH and LDIL together set all 32 bits.
    fn load_imm32(&mut self, reg: &str, value: u32) {
        emit!(self, "    LDIH {reg}, 0x{:04X}", value >> 16);
        emit!(self, "    LDIL {reg}, 0x{:04X}", value & 0xFFFF);
    }

    /// One short instruction in its own short-mode block.
    fn trampoline(&mut self, instruction: String) {
        self.line("    JMPS R!0");
        emit!(self, "    {instruction}");
        self.line("    S.RET");
    }

    fn reg_move(&mut self, short: bool, dst: usize, src: usize) {
        if dst == src {
            return;
        }
        let encodable = |r: usize| r <= 14 || r == 31;
        if short && encodable(dst) && encodable(src) {
            self.trampoline(alloc::format!("S.MOV R{dst}, R{src}"));
        } else {
            emit!(self, "    ADDI R{dst}, R{src}, 0");
        }
    }

    fn copy(&mut self, dst: usize, src: usize) {
        self.reg_move(self.short, dst, src);
    }

    /// The register `from_top` entries below the top of the cache.
    fn slot(&self, from_top: usize) -> usize {
        (self.head + CACHE_SIZE - from_top % CACHE_SIZE) % CACHE_SIZE + 1
    }

    fn spill(&mut self, reg: usize) {
        self.line("    ADDI R28, R28, -4");
        emit!(self, "    ST R{reg}, [R28 + 0]");
    }

    fn ensure_cached(&mut self, count: usize) {
        while self.depth < count {
            if self.depth == 0 {
                self.head = 0;
            }
            let reg = if self.depth == 0 { 1 } else { self.slot(self.depth) };
            emit!(self, "    LD R{reg}, [R28 + 0]");
            self.line("    ADDI R28, R28, 4");
            self.depth += 1;
        }
    }

    fn push_from(&mut self, src: usize) {
        if self.depth == CACHE_SIZE {
            let bottom = self.slot(self.depth - 1);
            self.spill(bottom);
        } else {
            self.depth += 1;
            if self.depth == 1 {
                self.head = 0;
                self.copy(1, src);
                return;
            }
        }
        self.head = (self.head + 1) % CACHE_SIZE;
        self.copy(self.head + 1, src);
    }

    /// Removes the top of the cache.
    fn shrink(&mut self) {
        if self.depth > 1 {
            self.head = (self.head + CACHE_SIZE - 1) % CACHE_SIZE;
        }
        self.depth -= 1;
    }

    fn pop_to(&mut self, dst: usize) {
        if self.depth == 0 {
            emit!(self, "    LD R{dst}, [R28 + 0]");
            self.line("    ADDI R28, R28, 4");
            return;
        }
        self.copy(dst, self.slot(0));
        self.shrink();
    }

    fn pop_discard(&mut self) {
        if self.depth == 0 {
            self.line("    ADDI R28, R28, 4");
        } else {
            self.shrink();
        }
    }

    fn peek_to(&mut self, dst: usize, from_top: usize) {
        self.ensure_cached(from_top + 1);
        self.copy(dst, self.slot(from_top));
    }

    fn flush(&mut self) {
        for from_top in (0..self.depth).rev() {
            self.spill(self.slot(from_top));
        }
        self.depth = 0;
    }

    fn reset_empty(&mut self) {
        self.depth = 0;
        self.head = 0;
    }

    /// Writes everything out before a jump or hand-written code.
    fn barrier(&mut self) {
        self.flush();
        self.reset_empty();
    }

    fn program_end(&mut self, foundation: bool) {
        if foundation {
            // A U-mode process ends with proc_exit(0) instead of HALT.
            self.line("    ADDI R1, R0, 0");
            emit!(self, "    SYSCALL 0x{SYSCALL_PROC_EXIT:02X}");
        } else {
            self.line("    HALT");
        }
    }

    /// `ret` and `retn`: restores the caller's frame, past the arguments.
    fn leave(&mut self, frame: u32, arguments: u32) {
        self.line("    LD R31, [R26 + 4]");
        self.line("    LD R15, [R26 + 0]");
        self.line("    ADDI R28, R26, 0");
        let restore = frame + 4 * arguments;
        if restore != 0 {
            emit!(self, "    ADDI R28, R28, {restore}");
        }
    }

    fn instruction(
        &mut self,
        program: &Program,
        inst: &Instruction,
        current: Option<&str>,
        debug: bool,
        // Short mode pays off for this instruction.
        planned: bool,
    ) -> Result<()> {
        let op = inst.op;
        if debug && op != Op::Asm {
            let arg = match &inst.arg {
                crate::front::Arg::None => String::new(),
                crate::front::Arg::Int(v) => v.to_string(),
                crate::front::Arg::Text(t) => t.to_string(),
            };
            let line = alloc::format!("    ; {} {arg}", op.name());
            self.line(line.trim_end());
        }
        let frame_info = || -> Result<(u32, u32, u32)> {
            let Some(meta) = current.and_then(|f| program.functions.get(f)) else {
                bail!("'{}' emitted outside of function", op.name());
            };
            let frame = 4 * (2 + meta.n_locals + meta.argcount);
            Ok((frame, meta.argcount, meta.n_locals))
        };
        match op {
            Op::Push => {
                let value = inst.int();
                if planned && (0..=0xFF).contains(&value) {
                    self.trampoline(alloc::format!("S.LDI R13, 0x{value:02X}"));
                } else if value == 0 {
                    self.reg_move(planned, 13, 0);
                } else {
                    self.load_imm32("R13", value as u32);
                }
                self.push_from(13);
            }
            Op::Arg | Op::ArgAddr => {
                let (_, argcount, n_locals) = frame_info()?;
                let index = inst.int();
                if index < 0 || index >= argcount as i64 {
                    bail!("argument index out of range for {}: {index}", current.unwrap_or(""));
                }
                // Frame: saved frame base, return address, locals, arguments.
                let offset = 4 * (2 + n_locals + index as u32);
                if op == Op::Arg {
                    emit!(self, "    LD R13, [R26 + {offset}]");
                } else {
                    emit!(self, "    ADDI R13, R26, {offset}");
                }
                self.push_from(13);
            }
            Op::LocalAddr => {
                let offset = 4 * (2 + inst.int());
                emit!(self, "    ADDI R13, R26, {offset}");
                self.push_from(13);
            }
            Op::Call => {
                self.flush();
                let name = inst.text();
                let Some(meta) = program.functions.get(name) else {
                    bail!("call to unknown function in emitter: {name}");
                };
                let frame = 4 * (2 + meta.n_locals + meta.argcount);
                self.line("    ADDI R14, R28, 0");
                emit!(self, "    ADDI R28, R28, -{frame}");
                for j in 0..meta.argcount {
                    emit!(self, "    LD R15, [R14 + {}]", 4 * (meta.argcount - 1 - j));
                    emit!(self, "    ST R15, [R28 + {}]", 4 * (2 + meta.n_locals + j));
                }
                emit!(self, "    JAL {name}");
            }
            Op::Ret => {
                self.flush();
                let (frame, argcount, _) = frame_info()?;
                // The return value is at R28; keep it across the teardown.
                self.line("    LD R13, [R28 + 0]");
                self.leave(frame, argcount);
                self.line("    ADDI R28, R28, -4");
                self.line("    ST R13, [R28 + 0]");
                self.line("    ADDI R26, R15, 0");
                self.line("    JR R31");
            }
            Op::Retn => {
                // The callee's values are discarded, so no flush.
                self.reset_empty();
                let (frame, argcount, _) = frame_info()?;
                self.leave(frame, argcount);
                self.line("    ADDI R26, R15, 0");
                self.line("    JR R31");
            }
            Op::Add | Op::Sub | Op::Mul | Op::Div | Op::Mod | Op::And | Op::Or | Op::Xor
            | Op::Shl | Op::Shr => {
                self.pop_to(14);
                self.pop_to(13);
                let mnemonic = match op {
                    Op::Add => "ADD",
                    Op::Sub => "SUB",
                    Op::Mul => "MUL",
                    Op::Div => "DIV",
                    Op::Mod => "MOD",
                    Op::And => "AND",
                    Op::Or => "OR",
                    Op::Xor => "XOR",
                    Op::Shl => "SLL",
                    _ => "SRA",
                };
                emit!(self, "    {mnemonic} R13, R13, R14");
                self.push_from(13);
            }
            Op::Neg => {
                self.pop_to(13);
                self.line("    SUB R13, R0, R13");
                self.push_from(13);
            }
            Op::Not => {
                self.pop_to(13);
                self.load_imm32("R14", 0xFFFF_FFFF);
                self.line("    XOR R13, R13, R14");
                self.push_from(13);
            }
            Op::Ld | Op::Ldb | Op::Ldh => {
                self.pop_to(13);
                emit!(self, "    {} R13, [R13 + 0]", match op {
                    Op::Ld => "LD",
                    Op::Ldb => "LDB",
                    _ => "LDH",
                });
                self.push_from(13);
            }
            Op::St | Op::Stb | Op::Sth => {
                self.pop_to(14);
                self.pop_to(13);
                self.line(match op {
                    Op::St => "    ST R13, [R14 + 0]",
                    Op::Stb => "    STB [R14 + 0], R13",
                    _ => "    STH [R14 + 0], R13",
                });
            }
            Op::Eq => {
                self.pop_to(14);
                self.pop_to(13);
                self.line("    XOR R13, R13, R14");
                self.load_imm32("R15", 1);
                self.line("    SLTU R13, R13, R15");
                self.line("    XOR R13, R13, R15");
                self.push_from(13);
            }
            Op::Neq | Op::Lt | Op::Gt => {
                self.pop_to(14);
                self.pop_to(13);
                match op {
                    Op::Neq => {
                        self.line("    XOR R13, R13, R14");
                        self.line("    SLTU R13, R0, R13");
                    }
                    Op::Lt => self.line("    SLT R13, R13, R14"),
                    _ => self.line("    SLT R13, R14, R13"),
                }
                self.load_imm32("R14", 1);
                self.line("    XOR R13, R13, R14");
                self.push_from(13);
            }
            Op::Le | Op::Ge => {
                self.pop_to(14);
                self.pop_to(13);
                self.line(if op == Op::Le {
                    "    SLT R13, R14, R13"
                } else {
                    "    SLT R13, R13, R14"
                });
                self.push_from(13);
            }
            Op::Dup => {
                self.peek_to(13, 0);
                self.push_from(13);
            }
            Op::Drop => self.pop_discard(),
            Op::Swap => {
                self.ensure_cached(2);
                let (top, second) = (self.slot(0), self.slot(1));
                self.copy(13, top);
                self.copy(top, second);
                self.copy(second, 13);
            }
            Op::Over => {
                self.peek_to(13, 1);
                self.push_from(13);
            }
            Op::Rot => {
                self.ensure_cached(3);
                let (c, b, a) = (self.slot(0), self.slot(1), self.slot(2));
                self.copy(13, a);
                self.copy(14, b);
                self.copy(15, c);
                self.copy(c, 13);
                self.copy(b, 15);
                self.copy(a, 14);
            }
            Op::Nip => {
                self.pop_to(13);
                self.pop_discard();
                self.push_from(13);
            }
            Op::Tuck => {
                self.pop_to(14);
                self.pop_to(13);
                self.push_from(14);
                self.push_from(13);
                self.push_from(14);
            }
            Op::Sgn => {
                self.pop_to(13);
                self.load_imm32("R14", 31);
                self.line("    SRA R13, R13, R14");
                self.load_imm32("R14", 1);
                self.line("    AND R13, R13, R14");
                self.push_from(13);
            }
            Op::StackSize => {
                self.load_imm32("R13", program.stack_size);
                self.push_from(13);
            }
            Op::Asm => {
                self.barrier();
                for line in inst.text().lines() {
                    self.line(line);
                }
            }
            Op::Jmp => {
                self.barrier();
                emit!(self, "    JMP {}", inst.text());
            }
            Op::Jz | Op::Jnz => {
                self.pop_to(13);
                self.barrier();
                let branch = if op == Op::Jz { "BEQ" } else { "BNE" };
                emit!(self, "    {branch} R13, R0, {}", inst.text());
            }
            Op::Halt => {
                self.barrier();
                self.program_end(program.foundation);
            }
        }
        Ok(())
    }
}

/// `^\s*S\.[A-Z]+\b`
fn is_short_instruction(line: &str) -> bool {
    let Some(rest) = line.trim_start().strip_prefix("S.") else {
        return false;
    };
    let after = rest.trim_start_matches(|c: char| c.is_ascii_uppercase());
    after.len() < rest.len()
        && !after.chars().next().is_some_and(|c| c.is_alphanumeric() || c == '_')
}

/// The `S.RET` line of a short-mode block starting at `start`.
fn short_block_end(lines: &[String], start: usize) -> Option<usize> {
    if !matches!(lines.get(start)?.trim(), "JMPS 0" | "JMPS R!0") {
        return None;
    }
    for (i, line) in lines.iter().enumerate().skip(start + 1) {
        if line.trim() == "S.RET" {
            let body = &lines[start + 1..i];
            return (!body.is_empty() && body.iter().all(|l| is_short_instruction(l))).then_some(i);
        }
        if !is_short_instruction(line) {
            return None;
        }
    }
    None
}

/// Joins consecutive short-mode blocks.
fn coalesce(lines: Vec<String>) -> Vec<String> {
    let mut out: Vec<String> = Vec::with_capacity(lines.len());
    let mut i = 0;
    while i < lines.len() {
        let Some(end) = short_block_end(&lines, i) else {
            out.push(lines[i].clone());
            i += 1;
            continue;
        };
        let mut bodies = alloc::vec![(i + 1, end)];
        let mut gaps: Vec<usize> = Vec::new();
        let mut j = end + 1;
        loop {
            let mut k = j;
            while lines.get(k).is_some_and(|l| {
                let text = l.trim();
                text.is_empty() || text.starts_with(';')
            }) {
                k += 1;
            }
            gaps.extend(j..k);
            let Some(next_end) = short_block_end(&lines, k) else {
                j = k;
                break;
            };
            bodies.push((k + 1, next_end));
            j = next_end + 1;
        }
        if bodies.len() == 1 {
            out.extend_from_slice(&lines[i..=end]);
        } else {
            out.push("    JMPS R!0".to_string());
            for (from, to) in bodies {
                out.extend_from_slice(&lines[from..to]);
            }
            out.push("    S.RET".to_string());
        }
        out.extend(gaps.into_iter().map(|g| lines[g].clone()));
        i = j;
    }
    out
}

/// The instructions of function `name`, up to the next function.
fn function_end(program: &Program, name: &str) -> usize {
    let start = program.labels[name];
    program
        .functions
        .keys()
        .map(|f| program.labels[f])
        .filter(|&pc| pc > start)
        .min()
        .unwrap_or(program.instructions.len())
}

fn data_lines(out: &mut Vec<String>, data: &[(u32, Vec<u8>)]) {
    let mut emitted: BTreeSet<u32> = BTreeSet::new();
    for (address, bytes) in data {
        if emitted.insert(*address) {
            out.push(alloc::format!(".ORG {}", format_imm(*address)));
        }
        let mut line = String::from(".DB ");
        for (i, byte) in bytes.iter().enumerate() {
            if i != 0 {
                line += ", ";
            }
            line += &alloc::format!("0x{byte:02X}");
        }
        out.push(line);
    }
}

fn emit_program(program: &Program, options: &Options, org: u32) -> Result<String> {
    if program.stack_size > STACK_SIZE_BYTES {
        bail!(
            "effective stack size {} exceeds fixed capacity {STACK_SIZE_BYTES}",
            program.stack_size
        );
    }
    if let Some(required) = program.required_stack_size {
        if required > program.stack_size {
            bail!(
                "required stack size {required} exceeds effective stack size {}",
                program.stack_size
            );
        }
    }
    let foundation = program.foundation;
    for label in [ENTRY_LABEL, CODE_END_LABEL] {
        if program.labels.contains_key(label) {
            bail!("label '{label}' is reserved");
        }
    }
    let mut labels_by_pc: BTreeMap<usize, Vec<&str>> = BTreeMap::new();
    for (name, &pc) in &program.labels {
        labels_by_pc.entry(pc).or_default().push(name);
    }

    let use_short = !options.no_short_mode;
    let plan = plan_short_mode(&program.instructions, use_short);
    let mut e = Emitter {
        lines: Vec::new(),
        short: use_short,
        depth: 0,
        head: 0,
    };
    if foundation {
        // The kernel sets USP to the declared stack top.
        emit!(e, ".PROTECTED {}, {}", format_imm(program.stack_top), format_imm(program.stack_size));
        e.line(".PERM rx");
    }
    if org == 0 {
        e.line(".ORG 0x00000000");
    } else {
        emit!(e, ".ORG {}", format_imm(org));
    }
    emit!(e, "{ENTRY_LABEL}:");
    if !foundation {
        e.load_imm32("R28", program.stack_top);
    }
    if !program.irq_handlers.is_empty() {
        // R30 holds the dispatcher; each vector slot gets a `JR R30`.
        e.line("    LDIH R30, __solc_irq_dispatch");
        e.line("    LDIL R30, __solc_irq_dispatch");
        e.load_imm32("R13", 0xFFFF_0000);
        e.load_imm32("R14", (0x0B << 26) | (30 << 21));
        for irq in 0..16 {
            emit!(e, "    ST R14, [R13 + {}]", 0x100 + irq * 4);
        }
    }

    let mut current: Option<&str> = None;
    for (pc, inst) in program.instructions.iter().enumerate() {
        if let Some(labels) = labels_by_pc.get(&pc) {
            e.barrier();
            let mut labels = labels.clone();
            // The prologue comes before any loop label at the same place.
            labels.sort_by_key(|name| (!program.functions.contains_key(*name), *name));
            for name in labels {
                emit!(e, "{name}:");
                if program.functions.contains_key(name) {
                    current = Some(name);
                    e.reg_move(use_short, 3, 26);
                    e.line("    ST R3, [R28 + 0]");
                    e.reg_move(use_short, 3, 31);
                    e.line("    ST R3, [R28 + 4]");
                    e.reg_move(use_short, 26, 28);
                }
            }
        }
        e.instruction(program, inst, current, options.debug, use_short && plan[pc])?;
    }

    if program.instructions.last().is_none_or(|x| x.op != Op::Halt) {
        e.flush();
        e.program_end(foundation);
    }

    // IRQ dispatcher: save registers, call the handler for CAUSE, IRET.
    if !program.irq_handlers.is_empty() {
        for label in ["__solc_irq_dispatch", "__solc_irq_restore"] {
            if program.labels.contains_key(label) {
                bail!("solc IRQ dispatcher label is reserved");
            }
        }
        e.line("__solc_irq_dispatch:");
        e.line("    ADDI R28, R28, -124");
        for reg in (1..32).filter(|&r| r != 28) {
            emit!(e, "    ST R{reg}, [R28 + {}]", (reg - 1) * 4);
        }
        e.load_imm32("R13", 0xFFFF_0288);
        e.line("    LD R14, [R13 + 0]");
        for irq in program.irq_handlers.keys() {
            emit!(e, "    ADDI R15, R0, {irq}");
            emit!(e, "    BEQ R14, R15, __solc_irq_case_{irq}");
        }
        e.line("    JMP __solc_irq_restore");
        for (irq, name) in &program.irq_handlers {
            let case = alloc::format!("__solc_irq_case_{irq}");
            if program.labels.contains_key(&case) {
                bail!("solc IRQ label is reserved: {case}");
            }
            let (Some(&start), Some(meta)) = (program.labels.get(name), program.functions.get(name))
            else {
                bail!("unknown IRQ handler: {name}");
            };
            let end = function_end(program, name);
            if program.instructions[start..end].iter().any(|x| x.op == Op::Ret) {
                bail!("IRQ handler '{name}' cannot return a value");
            }
            emit!(e, "{case}:");
            emit!(e, "    ADDI R28, R28, -{}", 4 * (2 + meta.n_locals));
            emit!(e, "    JAL {name}");
            e.line("    JMP __solc_irq_restore");
        }
        e.line("__solc_irq_restore:");
        for reg in (1..32).filter(|&r| r != 28) {
            emit!(e, "    LD R{reg}, [R28 + {}]", (reg - 1) * 4);
        }
        e.line("    ADDI R28, R28, 124");
        e.line("    IRET");
    }

    let mut lines = coalesce(e.lines);
    if foundation {
        lines.push(alloc::format!("{CODE_END_LABEL}:"));
        // Read-only data in an R block, variables in a zeroed RW block.
        if !program.read_only_data.is_empty() {
            lines.push(".PERM r".to_string());
            let mut data = program.read_only_data.clone();
            data.sort();
            data_lines(&mut lines, &data);
        }
        if program.var_end > program.var_base {
            let size = program.var_end - program.var_base;
            lines.push(".PERM rw".to_string());
            lines.push(alloc::format!(".ORG {}", format_imm(program.var_base)));
            for offset in (0..size).step_by(64) {
                let count = (size - offset).min(64) as usize;
                let mut line = String::from(".DB 0");
                for _ in 1..count {
                    line += ", 0";
                }
                lines.push(line);
            }
        }
    } else {
        data_lines(&mut lines, &program.read_only_data);
    }
    Ok(lines.join("\n"))
}

fn rodata_end(program: &Program) -> u64 {
    program
        .read_only_data
        .iter()
        .map(|(address, data)| *address as u64 + data.len() as u64)
        .max()
        .unwrap_or(program.rodata_base as u64)
}

/// The end of the code, by assembling everything before the data.
fn code_end(asm: &str, files: &dyn Files) -> Result<u32> {
    let marker = alloc::format!("\n{CODE_END_LABEL}:");
    let end = asm.find(&marker).map_or(asm.len(), |p| p + marker.len());
    let mut assembler = Assembler::new(true, true, files);
    assembler
        .assemble(&asm[..end], "<input>", ".")
        .map_err(|e| error!("cannot assemble Foundation program: {e}"))?;
    let Some(address) = assembler.symbol(CODE_END_LABEL) else {
        bail!("cannot assemble Foundation program: missing {CODE_END_LABEL}");
    };
    Ok(address as u32)
}

fn check_layout(program: &Program, org: u32, code_end: u32) -> Result<()> {
    let Some(&(slot_start, slot_end)) = FOUNDATION_SLOTS.iter().find(|s| s.0 <= org && org < s.1)
    else {
        bail!(
            "origin {} is not inside a Foundation user slot (0x00400000..0x00FFFFFF)",
            format_imm(org)
        );
    };
    let size = program.stack_size;
    if program.stack_top % 4 != 0 || size % 4 != 0 || size == 0 {
        bail!("Foundation stack top and size must be nonzero multiples of 4");
    }
    let mut ranges: Vec<(&str, i64, i64)> = alloc::vec![("code", org as i64, code_end as i64)];
    if let Some(start) = program.read_only_data.iter().map(|(a, _)| *a).min() {
        ranges.push(("rodata", start as i64, rodata_end(program) as i64));
    }
    if program.var_end > program.var_base {
        ranges.push(("variables", program.var_base as i64, program.var_end as i64));
    }
    let top = program.stack_top as i64;
    ranges.push(("stack", top - size as i64, top));
    for &(name, start, end) in &ranges {
        if start < slot_start as i64 || end > slot_end as i64 {
            bail!(
                "Foundation {name} {}..{} does not fit the user slot {}..{}",
                format_imm(start as u32),
                format_imm(end as u32),
                format_imm(slot_start),
                format_imm(slot_end)
            );
        }
    }
    let mut ordered = ranges.clone();
    ordered.sort_by_key(|r| r.1);
    for pair in ordered.windows(2) {
        if pair[1].1 < pair[0].2 {
            bail!("Foundation {} overlaps {}", pair[0].0, pair[1].0);
        }
    }
    if ordered.iter().zip(&ranges).any(|(a, b)| a.0 != b.0) {
        bail!("Foundation layout must place code, rodata, variables and stack in ascending order");
    }
    Ok(())
}

pub fn compile(
    source: &str,
    source_path: Option<&str>,
    options: &Options,
    files: &dyn Files,
) -> Result<Compiled> {
    let mut warnings = Vec::new();
    let mut program = compile_program(source, source_path, options, files, &mut warnings)?;
    if !program.foundation {
        let capacity = (program.stack_size as u64).min(program.stack_top as u64 + 4) as u32;
        stack::check(&program, capacity & !3)?;
        let asm = emit_program(&program, options, options.org.unwrap_or(0))?;
        return Ok(Compiled { asm, warnings });
    }

    let origin = options.org.unwrap_or(FOUNDATION_ORIGIN);
    let (user_var_base, user_rodata_base) = (program.explicit_var_base, program.explicit_rodata_base);
    stack::check(&program, program.stack_size & !3)?;
    // rodata follows the code and the variables follow rodata. The code size
    // does not depend on those addresses, so one recompilation converges.
    for _ in 0..4 {
        let asm = emit_program(&program, options, origin)?;
        let end = code_end(&asm, files)?;
        let align = |value: u64| ((value + 3) & !3) as u32;
        let rodata_base = if user_rodata_base { program.rodata_base } else { align(end as u64) };
        let data_end = rodata_base as u64 + (rodata_end(&program) - program.rodata_base as u64);
        let var_base = if user_var_base { program.var_base } else { align(data_end) };
        if rodata_base == program.rodata_base && var_base == program.var_base {
            check_layout(&program, origin, end)?;
            return Ok(Compiled { asm, warnings });
        }
        let mut layout = options.clone();
        layout.var_base = options.var_base.or((!user_var_base).then_some(var_base));
        layout.rodata_base = options.rodata_base.or((!user_rodata_base).then_some(rodata_base));
        warnings.clear();
        program = compile_program(source, source_path, &layout, files, &mut warnings)?;
    }
    bail!("Foundation layout did not converge")
}
