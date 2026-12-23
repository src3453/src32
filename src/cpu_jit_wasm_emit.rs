//! WebAssembly code generation for `jit-relaxed` regions: one region becomes
//! one module that exports `f(registers, entry, context) -> next_pc`, the same
//! contract as Cranelift's `compile_region`.
//!
//! The module imports the emulator's memory and function table (`e.m`, `e.t`),
//! so guest RAM, the software TLB and `BatchContext` are ordinary loads and
//! stores, and the memory helper is a `call_indirect`. Guest registers live in
//! wasm locals: every register the region uses is loaded on entry, and the
//! ones it writes are stored on exit and around the helper.
//!
//! Control flow: basic blocks are laid out in address order inside nested
//! `block`s, so a forward jump is a plain `br`. A backward jump goes through
//! the `br_table` that also serves the entry points, except a block that jumps
//! to itself, which gets its own `loop`.
use super::*;

/// Addresses and field offsets the code depends on. The unit tests run on a
/// 64-bit host, so these cannot be `offset_of!` here.
#[derive(Clone, Copy)]
pub(super) struct Layout {
    /// Function table index of `batch_memory`.
    pub helper: u32,
    pub context_fast: u32,
    pub context_effectful: u32,
    pub context_cycle_limit: u32,
    pub context_done_cycles: u32,
    pub context_done_instructions: u32,
    pub context_done_memory: u32,
    pub context_budget_stop: u32,
    pub fast_tag: u32,
    pub fast_flags: u32,
    pub fast_host: u32,
    pub fast_generation: u32,
    pub fast_physical: u32,
}

const I32: u8 = 0x7F;
const VOID: u8 = 0x40;

// Parameters, then the fixed locals; guest registers follow.
const REGISTERS: u32 = 0;
const STATE: u32 = 1;
const CONTEXT: u32 = 2;
const PC: u32 = 3;
const COUNT: u32 = 4;
const CYCLES: u32 = 5;
const LIMIT: u32 = 6;
const MEMORY: u32 = 7;
const BUDGET: u32 = 8;
const TABLE: u32 = 9;
const EFFECTFUL: u32 = 10;
const ADDRESS: u32 = 11;
const SLOT: u32 = 12;
const HOST: u32 = 13;
const VALUE: u32 = 14;
const FIRST_GUEST: u32 = 15;

#[derive(Clone, Copy, PartialEq, Eq)]
struct Label(u32);

#[derive(Default)]
struct Code {
    bytes: Vec<u8>,
    labels: Vec<Label>,
    next_label: u32,
}

fn leb(bytes: &mut Vec<u8>, mut value: u32) {
    while value >= 0x80 {
        bytes.push(value as u8 | 0x80);
        value >>= 7;
    }
    bytes.push(value as u8);
}

fn sleb(bytes: &mut Vec<u8>, mut value: i32) {
    loop {
        let byte = (value & 0x7F) as u8;
        value >>= 7;
        if (value == 0 && byte & 0x40 == 0) || (value == -1 && byte & 0x40 != 0) {
            bytes.push(byte);
            return;
        }
        bytes.push(byte | 0x80);
    }
}

mod op {
    pub const BLOCK: u8 = 0x02;
    pub const LOOP: u8 = 0x03;
    pub const IF: u8 = 0x04;
    pub const ELSE: u8 = 0x05;
    pub const END: u8 = 0x0B;
    pub const BR: u8 = 0x0C;
    pub const BR_TABLE: u8 = 0x0E;
    pub const CALL_INDIRECT: u8 = 0x11;
    pub const GET: u8 = 0x20;
    pub const SET: u8 = 0x21;
    pub const TEE: u8 = 0x22;
    pub const LOAD: u8 = 0x28;
    pub const LOAD64: u8 = 0x29;
    pub const LOAD8_U: u8 = 0x2D;
    pub const LOAD16_U: u8 = 0x2F;
    pub const STORE: u8 = 0x36;
    pub const STORE64: u8 = 0x37;
    pub const STORE8: u8 = 0x3A;
    pub const STORE16: u8 = 0x3B;
    pub const CONST: u8 = 0x41;
    pub const CONST64: u8 = 0x42;
    pub const EQ: u8 = 0x46;
    pub const NE: u8 = 0x47;
    pub const LT_S: u8 = 0x48;
    pub const LT_U: u8 = 0x49;
    pub const GT_U: u8 = 0x4B;
    pub const LE_U: u8 = 0x4D;
    pub const ADD: u8 = 0x6A;
    pub const SUB: u8 = 0x6B;
    pub const MUL: u8 = 0x6C;
    pub const DIV_S: u8 = 0x6D;
    pub const DIV_U: u8 = 0x6E;
    pub const REM_S: u8 = 0x6F;
    pub const AND: u8 = 0x71;
    pub const OR: u8 = 0x72;
    pub const XOR: u8 = 0x73;
    pub const SHL: u8 = 0x74;
    pub const SHR_S: u8 = 0x75;
    pub const SHR_U: u8 = 0x76;
    pub const ROTL: u8 = 0x77;
    pub const ADD64: u8 = 0x7C;
    pub const MUL64: u8 = 0x7E;
    pub const SHR_U64: u8 = 0x88;
    pub const WRAP: u8 = 0xA7;
    pub const EXTEND_S: u8 = 0xAC;
}

impl Code {
    fn op(&mut self, op: u8) {
        self.bytes.push(op);
    }

    fn ops(&mut self, ops: &[u8]) {
        self.bytes.extend_from_slice(ops);
    }

    fn get(&mut self, local: u32) {
        self.op(op::GET);
        leb(&mut self.bytes, local);
    }

    fn set(&mut self, local: u32) {
        self.op(op::SET);
        leb(&mut self.bytes, local);
    }

    fn tee(&mut self, local: u32) {
        self.op(op::TEE);
        leb(&mut self.bytes, local);
    }

    fn constant(&mut self, value: u32) {
        self.op(op::CONST);
        sleb(&mut self.bytes, value as i32);
    }

    /// `local = value`
    fn assign(&mut self, local: u32, value: u32) {
        self.constant(value);
        self.set(local);
    }

    /// `local += value`
    fn adjust(&mut self, local: u32, value: u32) {
        if value != 0 {
            self.get(local);
            self.constant(value);
            self.op(op::ADD);
            self.set(local);
        }
    }

    /// Alignment hint 0: guest accesses may be unaligned.
    fn memory(&mut self, op: u8, offset: u32) {
        self.op(op);
        self.op(0);
        leb(&mut self.bytes, offset);
    }

    fn open(&mut self, op: u8) -> Label {
        let label = Label(self.next_label);
        self.next_label += 1;
        self.ops(&[op, VOID]);
        self.labels.push(label);
        label
    }

    fn close(&mut self) {
        self.op(op::END);
        self.labels.pop().expect("open label");
    }

    fn depth(&self, label: Label) -> u32 {
        let position = self.labels.iter().rposition(|&l| l == label);
        (self.labels.len() - 1 - position.expect("label in scope")) as u32
    }

    fn br(&mut self, label: Label) {
        let depth = self.depth(label);
        self.op(op::BR);
        leb(&mut self.bytes, depth);
    }

    /// Byte-swap the i32 on the stack; `VALUE` is scratch.
    fn swap32(&mut self) {
        self.tee(VALUE);
        self.constant(8);
        self.op(op::ROTL);
        self.constant(0x00FF_00FF);
        self.op(op::AND);
        self.get(VALUE);
        self.constant(24);
        self.op(op::ROTL);
        self.constant(0xFF00_FF00);
        self.ops(&[op::AND, op::OR]);
    }

    /// Byte-swap the low 16 bits of the i32 on the stack, zero-extending.
    fn swap16(&mut self) {
        self.tee(VALUE);
        self.constant(8);
        self.op(op::SHL);
        self.constant(0xFF00);
        self.op(op::AND);
        self.get(VALUE);
        self.constant(8);
        self.op(op::SHR_U);
        self.constant(0xFF);
        self.ops(&[op::AND, op::OR]);
    }
}

/// Registers an instruction reads and writes, as bit masks without r0.
fn register_use(instruction: Instruction) -> (u32, u32) {
    use Instruction::*;
    let (reads, writes) = match instruction {
        Add { rd, rs1, rs2 }
        | Sub { rd, rs1, rs2 }
        | And { rd, rs1, rs2 }
        | Or { rd, rs1, rs2 }
        | Xor { rd, rs1, rs2 }
        | Slt { rd, rs1, rs2 }
        | Sltu { rd, rs1, rs2 }
        | Sll { rd, rs1, rs2 }
        | Sla { rd, rs1, rs2 }
        | Srl { rd, rs1, rs2 }
        | Sra { rd, rs1, rs2 }
        | Mul { rd, rs1, rs2 }
        | Mulh { rd, rs1, rs2 }
        | Div { rd, rs1, rs2 }
        | Divu { rd, rs1, rs2 }
        | Mod { rd, rs1, rs2 } => (1u32 << rs1 | 1 << rs2, 1u32 << rd),
        Addi { rd, rs1, .. } => (1 << rs1, 1 << rd),
        Ldil { rd, .. } | Ldih { rd, .. } => (1 << rd, 1 << rd),
        Beq { rs1, rs2, .. } | Bne { rs1, rs2, .. } => (1 << rs1 | 1 << rs2, 0),
        Jal { .. } => (0, 1 << REG_LR),
        Jr { rd } => (1 << rd, 0),
        Jalr { rd } => (1 << rd, 1 << REG_LR),
        Cpuid => (0, 1 << REG_CPUID | 1 << REG_FEATURES | 1 << 3),
        Ld { rd, base, .. } | Ldh { rd, base, .. } | Ldb { rd, base, .. } => {
            (1 << base, 1 << rd)
        }
        St { rd, base, .. } | Sth { rd, base, .. } | Stb { rd, base, .. } => {
            (1 << base | 1 << rd, 0)
        }
        _ => (0, 0),
    };
    (reads & !1, writes & !1)
}

struct Emitter<'a> {
    code: Code,
    layout: &'a Layout,
    /// Local of each guest register used by the region.
    locals: [u32; 32],
    written: u32,
    exit: Label,
    code_page: u32,
}

/// Position of an instruction in its basic block: cycles and instructions of
/// the whole block (already added to the counters at its head) and up to and
/// including this instruction.
#[derive(Clone, Copy)]
struct Progress {
    block_cycles: u32,
    block_count: u32,
    cycles: u32,
    count: u32,
}

impl Emitter<'_> {
    fn load(&mut self, register: u8) {
        if register == 0 {
            self.code.constant(0);
        } else {
            self.code.get(self.locals[usize::from(register)]);
        }
    }

    /// Whether the value for `register` is used; r0 discards it, and nothing
    /// that computes it has a side effect.
    fn store(&mut self, register: u8) {
        if register == 0 {
            self.code.op(0x1A); // drop
        } else {
            self.code.set(self.locals[usize::from(register)]);
        }
    }

    fn for_registers(mask: u32) -> impl Iterator<Item = u32> {
        (1..32).filter(move |register| mask & (1 << register) != 0)
    }

    fn flush(&mut self) {
        for register in Self::for_registers(self.written) {
            self.code.get(REGISTERS);
            self.code.get(self.locals[register as usize]);
            self.code.memory(op::STORE, register * 4);
        }
    }

    fn reload(&mut self, mask: u32) {
        for register in Self::for_registers(mask) {
            self.code.get(REGISTERS);
            self.code.memory(op::LOAD, register * 4);
            self.code.set(self.locals[register as usize]);
        }
    }

    fn exit_to(&mut self, pc: u32) {
        self.code.assign(PC, pc);
        let exit = self.exit;
        self.code.br(exit);
    }

    /// Leave from the middle of a block, after `cycles` and `count` of it.
    fn exit_partial(&mut self, pc: u32, progress: Progress, cycles: u32, count: u32) {
        self.code
            .adjust(CYCLES, cycles.wrapping_sub(progress.block_cycles));
        self.code
            .adjust(COUNT, count.wrapping_sub(progress.block_count));
        self.exit_to(pc);
    }

    /// Straight-line instructions, JAL's and JALR's link write included.
    /// Mirrors `emit` of the Cranelift backend.
    fn instruction(&mut self, item: BlockInstruction) {
        use Instruction::*;
        match item.instruction {
            Nop | Dis { .. } | Jmp { .. } | Jr { .. } => {}
            Add { rd, rs1, rs2 }
            | Sub { rd, rs1, rs2 }
            | And { rd, rs1, rs2 }
            | Or { rd, rs1, rs2 }
            | Xor { rd, rs1, rs2 }
            | Slt { rd, rs1, rs2 }
            | Sltu { rd, rs1, rs2 }
            | Sll { rd, rs1, rs2 }
            | Sla { rd, rs1, rs2 }
            | Srl { rd, rs1, rs2 }
            | Sra { rd, rs1, rs2 }
            | Mul { rd, rs1, rs2 } => {
                self.load(rs1);
                self.load(rs2);
                // wasm masks shift counts by 31, as SRC32 does.
                self.code.op(match item.instruction {
                    Add { .. } => op::ADD,
                    Sub { .. } => op::SUB,
                    And { .. } => op::AND,
                    Or { .. } => op::OR,
                    Xor { .. } => op::XOR,
                    Slt { .. } => op::LT_S,
                    Sltu { .. } => op::LT_U,
                    Sll { .. } | Sla { .. } => op::SHL,
                    Srl { .. } => op::SHR_U,
                    Sra { .. } => op::SHR_S,
                    _ => op::MUL,
                });
                self.store(rd);
            }
            Mulh { rd, rs1, rs2 } => {
                self.load(rs1);
                self.code.op(op::EXTEND_S);
                self.load(rs2);
                self.code.ops(&[op::EXTEND_S, op::MUL64, op::CONST64, 32]);
                self.code.ops(&[op::SHR_U64, op::WRAP]);
                self.store(rd);
            }
            Div { rd, rs1, rs2 } | Divu { rd, rs1, rs2 } | Mod { rd, rs1, rs2 } => {
                self.division(item.instruction, rs1, rs2);
                self.store(rd);
            }
            Addi { rd, rs1, imm } => {
                self.load(rs1);
                if imm != 0 {
                    self.code.constant(i32::from(imm) as u32);
                    self.code.op(op::ADD);
                }
                self.store(rd);
            }
            Ldil { rd, imm } | Ldih { rd, imm } => {
                let high = matches!(item.instruction, Ldih { .. });
                let (mask, bits) = if high {
                    (0xFFFF, u32::from(imm) << 16)
                } else {
                    (0xFFFF_0000, u32::from(imm))
                };
                self.load(rd);
                self.code.constant(mask);
                self.code.op(op::AND);
                self.code.constant(bits);
                self.code.op(op::OR);
                self.store(rd);
            }
            Jal { .. } | Jalr { .. } => {
                self.code.constant(item.pc.wrapping_add(4));
                self.store(REG_LR as u8);
            }
            Cpuid => {
                self.code.constant(CPU_ID);
                self.store(REG_CPUID as u8);
                self.code.constant(CPU_FEATURES);
                self.store(REG_FEATURES as u8);
                self.code.constant(0);
                self.store(3);
            }
            _ => unreachable!("only supported instructions reach the emitter"),
        }
    }

    /// x/0 = 0, x%0 = 0, MIN/-1 = MIN and MIN%-1 = 0 (wasm traps on the
    /// first three; its rem_s already gives 0 for the last).
    fn division(&mut self, instruction: Instruction, rs1: u8, rs2: u8) {
        let remainder = matches!(instruction, Instruction::Mod { .. });
        let signed = !matches!(instruction, Instruction::Divu { .. });
        self.load(rs2);
        self.code.tee(HOST);
        self.code.ops(&[op::IF, I32]);
        if signed && !remainder {
            // x / -1 = -x, which wraps MIN to MIN.
            self.code.get(HOST);
            self.code.constant(u32::MAX);
            self.code.ops(&[op::EQ, op::IF, I32]);
            self.code.constant(0);
            self.load(rs1);
            self.code.ops(&[op::SUB, op::ELSE]);
        }
        self.load(rs1);
        self.code.get(HOST);
        self.code.op(match (remainder, signed) {
            (true, _) => op::REM_S,
            (false, true) => op::DIV_S,
            (false, false) => op::DIV_U,
        });
        if signed && !remainder {
            self.code.op(op::END);
        }
        self.code.op(op::ELSE);
        self.code.constant(0);
        self.code.op(op::END);
    }

    /// Load or store through the software TLB, or else the memory helper.
    /// Mirrors `emit_fast_memory` and the slow path of `compile_region`.
    fn memory_instruction(&mut self, index: u32, item: BlockInstruction, progress: Progress) {
        use Instruction::*;
        let (base, offset, width, store) =
            memory_access(item.instruction).expect("memory instruction");
        let register = match item.instruction {
            Ld { rd, .. } | Ldh { rd, .. } | Ldb { rd, .. } | St { rd, .. } | Sth { rd, .. }
            | Stb { rd, .. } => rd,
            _ => unreachable!("memory instruction"),
        };
        let layout = *self.layout;
        let next = item.pc.wrapping_add(4);
        self.load(base);
        if offset != 0 {
            self.code.constant(i32::from(offset) as u32);
            self.code.op(op::ADD);
        }
        self.code.tee(ADDRESS);
        // Slots are 32 bytes: (page % FAST_SLOTS) * 32.
        self.code.constant(7);
        self.code.op(op::SHR_U);
        self.code.constant((FAST_SLOTS as u32 - 1) << 5);
        self.code.op(op::AND);
        self.code.get(TABLE);
        self.code.op(op::ADD);
        self.code.tee(SLOT);
        self.code.memory(op::LOAD, layout.fast_tag);
        self.code.get(ADDRESS);
        self.code.constant(12);
        self.code.ops(&[op::SHR_U, op::EQ]);
        self.code.get(SLOT);
        self.code.memory(op::LOAD, layout.fast_flags);
        let shift = if store { FAST_WRITE } else { FAST_READ }.trailing_zeros();
        if shift != 0 {
            self.code.constant(shift);
            self.code.op(op::SHR_U);
        }
        // `EQ` gives 0 or 1, so this also selects the flag bit.
        self.code.op(op::AND);
        if width != 1 {
            self.code.get(ADDRESS);
            self.code.constant(0xFFF);
            self.code.op(op::AND);
            self.code.constant(4096 - width);
            self.code.ops(&[op::LE_U, op::AND]);
        }
        self.code.open(op::IF);

        self.code.get(SLOT);
        self.code.memory(op::LOAD, layout.fast_host);
        self.code.get(ADDRESS);
        self.code.constant(0xFFF);
        self.code.ops(&[op::AND, op::ADD]);
        let load = match width {
            1 => op::LOAD8_U,
            2 => op::LOAD16_U,
            _ => op::LOAD,
        };
        if store {
            self.code.set(HOST);
            self.load(register);
            match width {
                1 => {
                    self.code.constant(0xFF);
                    self.code.op(op::AND);
                }
                2 => self.code.swap16(),
                _ => self.code.swap32(),
            }
            self.code.tee(VALUE);
            self.code.get(HOST);
            self.code.memory(load, 0);
            self.code.op(op::NE);
            self.code.open(op::IF);
            self.code.get(HOST);
            self.code.get(VALUE);
            self.code.memory(
                match width {
                    1 => op::STORE8,
                    2 => op::STORE16,
                    _ => op::STORE,
                },
                0,
            );
            self.code.get(SLOT);
            self.code.memory(op::LOAD, layout.fast_generation);
            self.code.set(HOST);
            for counter in [HOST, EFFECTFUL] {
                self.code.get(counter);
                self.code.get(counter);
                self.code.memory(op::LOAD64, 0);
                self.code.ops(&[op::CONST64, 1, op::ADD64]);
                self.code.memory(op::STORE64, 0);
            }
            // A store that changed this region's page: stop after it.
            self.code.get(SLOT);
            self.code.memory(op::LOAD, layout.fast_physical);
            self.code.constant(self.code_page);
            self.code.op(op::EQ);
            self.code.open(op::IF);
            self.code.assign(MEMORY, 1);
            self.exit_partial(next, progress, progress.cycles, progress.count);
            self.code.close();
            self.code.close();
        } else {
            self.code.memory(load, 0);
            match width {
                1 => {}
                2 => self.code.swap16(),
                _ => self.code.swap32(),
            }
            self.store(register);
        }

        self.code.op(op::ELSE);
        self.flush();
        self.code.get(CONTEXT);
        self.code.constant(index);
        self.code.get(CYCLES);
        self.code
            .constant(progress.block_cycles - progress.cycles);
        self.code.op(op::SUB);
        self.code.constant(layout.helper);
        self.code.ops(&[op::CALL_INDIRECT, 0, 0]);
        self.code.set(VALUE);
        if !store && register != 0 {
            self.reload(1 << register);
        }
        self.code.get(VALUE);
        self.code.open(op::IF);
        self.code.get(VALUE);
        self.code.constant(BATCH_STOP_AFTER);
        self.code.op(op::EQ);
        self.code.open(op::IF);
        self.code.assign(MEMORY, 1);
        self.exit_partial(next, progress, progress.cycles, progress.count);
        self.code.close();
        self.exit_partial(
            item.pc,
            progress,
            progress.cycles - latency(item.instruction) as u32,
            progress.count - 1,
        );
        self.code.close();
        // Devices may have run: no further block fits, so the region exits
        // before the next one and IRQ inputs are sampled again.
        self.code.assign(LIMIT, 0);
        self.code.close();
        self.code.assign(MEMORY, 1);
    }
}

/// The module for one region. `leaders[n]` is entry point `n`.
pub(super) fn emit_region(
    instructions: &[BlockInstruction],
    leaders: &[u32],
    code_page: u32,
    layout: &Layout,
) -> Vec<u8> {
    let (reads, written) = instructions.iter().fold((0, 0), |(reads, writes), item| {
        let (r, w) = register_use(item.instruction);
        (reads | r, writes | w)
    });
    let used = reads | written;
    let mut locals = [0; 32];
    let mut next_local = FIRST_GUEST;
    for register in 1..32 {
        if used & (1 << register) != 0 {
            locals[register] = next_local;
            next_local += 1;
        }
    }

    // Basic blocks in address order, as (start, end) instruction indices.
    let mut blocks: Vec<(usize, usize)> = Vec::new();
    let mut start = 0;
    while start < instructions.len() {
        let mut end = start + 1;
        while end < instructions.len()
            && !ends_block(instructions[end - 1].instruction)
            && !leaders.contains(&(end as u32))
            && instructions[end].pc == instructions[end - 1].pc.wrapping_add(4)
        {
            end += 1;
        }
        blocks.push((start, end));
        start = end;
    }
    let entry_of = |start: usize| {
        leaders
            .iter()
            .position(|&leader| leader as usize == start)
            .expect("basic blocks start at leaders") as u32
    };
    let block_at = |target: u32| {
        blocks
            .iter()
            .position(|&(start, _)| instructions[start].pc == target)
    };

    let mut code = Code::default();
    let exit = code.open(op::BLOCK);
    let mut e = Emitter {
        code,
        layout,
        locals,
        written,
        exit,
        code_page,
    };
    e.reload(used);
    e.code.get(CONTEXT);
    e.code.memory(op::LOAD, layout.context_fast);
    e.code.set(TABLE);
    e.code.get(CONTEXT);
    e.code.memory(op::LOAD, layout.context_effectful);
    e.code.set(EFFECTFUL);
    // Little-endian u64, clamped to 31 bits by the engine on wasm32.
    e.code.get(CONTEXT);
    e.code.memory(op::LOAD, layout.context_cycle_limit);
    e.code.set(LIMIT);

    let dispatch = e.code.open(op::LOOP);
    let mut labels = vec![Label(0); blocks.len()];
    for index in (0..blocks.len()).rev() {
        labels[index] = e.code.open(op::BLOCK);
    }
    e.code.get(STATE);
    e.code.op(op::BR_TABLE);
    leb(&mut e.code.bytes, leaders.len() as u32);
    // One target per entry point, then the default (entry 0).
    for &leader in leaders.iter().chain(leaders.first()) {
        let block = blocks
            .iter()
            .position(|&(start, _)| start == leader as usize)
            .expect("every leader starts a basic block");
        let depth = e.code.depth(labels[block]);
        leb(&mut e.code.bytes, depth);
    }

    for (block, &(start, end)) in blocks.iter().enumerate() {
        e.code.close();
        let items = &instructions[start..end];
        let first_pc = items[0].pc;
        let block_cycles: u32 = items.iter().map(|i| latency(i.instruction) as u32).sum();
        let block_count = items.len() as u32;
        let last = items[items.len() - 1];
        let fall_through = last.pc.wrapping_add(4);
        let taken = match last.instruction {
            Instruction::Beq { offset, .. }
            | Instruction::Bne { offset, .. }
            | Instruction::Jmp { offset }
            | Instruction::Jal { offset } => Some(Cpu::branch_target(fall_through, offset)),
            _ => None,
        };
        let own_loop = (taken == Some(first_pc)).then(|| e.code.open(op::LOOP));

        e.code.get(CYCLES);
        e.code.constant(block_cycles);
        e.code.op(op::ADD);
        e.code.tee(CYCLES);
        e.code.get(LIMIT);
        e.code.op(op::GT_U);
        e.code.open(op::IF);
        // Only meaningful to the engine when nothing ran, so it does not
        // matter that a helper access also takes this exit.
        e.code.assign(BUDGET, 1);
        e.code.adjust(CYCLES, block_cycles.wrapping_neg());
        e.exit_to(first_pc);
        e.code.close();
        e.code.adjust(COUNT, block_count);

        let mut cycles = 0;
        for (offset, item) in items.iter().enumerate() {
            cycles += latency(item.instruction) as u32;
            let progress = Progress {
                block_cycles,
                block_count,
                cycles,
                count: offset as u32 + 1,
            };
            if memory_access(item.instruction).is_some() {
                e.memory_instruction((start + offset) as u32, *item, progress);
            } else if !matches!(
                item.instruction,
                Instruction::Beq { .. } | Instruction::Bne { .. } | Instruction::Jalr { .. }
            ) {
                e.instruction(*item);
            }
        }

        let edge = |e: &mut Emitter<'_>, target: u32| match block_at(target) {
            Some(next) if next == block && own_loop.is_some() => {
                e.code.br(own_loop.expect("self loop"));
            }
            Some(next) if next > block => e.code.br(labels[next]),
            Some(next) => {
                e.code.assign(STATE, entry_of(blocks[next].0));
                e.code.br(dispatch);
            }
            None => e.exit_to(target),
        };
        match last.instruction {
            Instruction::Beq { rs1, rs2, .. } | Instruction::Bne { rs1, rs2, .. } => {
                e.load(rs1);
                e.load(rs2);
                e.code
                    .op(if matches!(last.instruction, Instruction::Beq { .. }) {
                        op::EQ
                    } else {
                        op::NE
                    });
                e.code.open(op::IF);
                edge(&mut e, taken.expect("static target"));
                e.code.close();
                edge(&mut e, fall_through);
            }
            Instruction::Jmp { .. } | Instruction::Jal { .. } => {
                edge(&mut e, taken.expect("static target"));
            }
            Instruction::Jr { rd } | Instruction::Jalr { rd } => {
                // JALR through r31 jumps to the old value.
                e.load(rd);
                e.code.set(PC);
                if matches!(last.instruction, Instruction::Jalr { .. }) {
                    e.instruction(last);
                }
                e.code.br(exit);
            }
            _ => edge(&mut e, fall_through),
        }
        if own_loop.is_some() {
            e.code.close();
        }
    }
    e.code.close(); // dispatch loop: every block has left it
    e.code.close(); // exit
    e.flush();
    for (local, op, offset) in [
        (COUNT, op::STORE, layout.context_done_instructions),
        (CYCLES, op::STORE, layout.context_done_cycles),
        (MEMORY, op::STORE8, layout.context_done_memory),
        (BUDGET, op::STORE8, layout.context_budget_stop),
    ] {
        e.code.get(CONTEXT);
        e.code.get(local);
        e.code.memory(op, offset);
    }
    e.code.get(PC);
    e.code.op(op::END);
    module(&e.code.bytes, next_local - PC)
}

/// Wrap a function body with `local_count` i32 locals into a module.
fn module(body: &[u8], local_count: u32) -> Vec<u8> {
    let mut out = b"\0asm\x01\0\0\0".to_vec();
    let mut section = |id: u8, contents: &[u8]| {
        out.push(id);
        leb(&mut out, contents.len() as u32);
        out.extend_from_slice(contents);
    };
    // Region and helper share one type: (i32, i32, i32) -> i32.
    section(1, &[1, 0x60, 3, I32, I32, I32, 1, I32]);
    section(
        2,
        &[
            2, 1, b'e', 1, b'm', 2, 0, 0, // memory, min 0
            1, b'e', 1, b't', 1, 0x70, 0, 0, // funcref table, min 0
        ],
    );
    section(3, &[1, 0]);
    section(7, &[1, 1, b'f', 0, 0]);
    let mut function = vec![1];
    leb(&mut function, local_count);
    function.push(I32);
    function.extend_from_slice(body);
    let mut contents = vec![1];
    leb(&mut contents, function.len() as u32);
    contents.extend_from_slice(&function);
    section(10, &contents);
    out
}

#[cfg(all(test, not(target_arch = "wasm32")))]
mod tests {
    //! The emitted module, run by wasmtime, against the Cranelift region for
    //! the same code: registers, guest memory, counters and next PC.
    use super::*;
    use crate::devices::ram::connect_ram_with_size;
    use wasmtime::{
        Caller, Engine, Func, FuncType, Instance, Memory, MemoryType, Module as WasmModule, Ref,
        RefType, Store, Table, TableType, Val, ValType,
    };

    const CODE: u32 = 0x4000;
    const DATA: u32 = 0x9000;
    // Placement inside the wasm memory.
    const WASM_REGISTERS: u32 = 0x100;
    const WASM_CONTEXT: u32 = 0x200;
    const WASM_COUNTERS: u32 = 0x300;
    const WASM_TABLE: u32 = 0x1000;
    const WASM_PAGE: u32 = 0x8000;
    const LAYOUT: Layout = Layout {
        helper: 0,
        context_fast: 0,
        context_effectful: 4,
        context_cycle_limit: 8,
        context_done_cycles: 16,
        context_done_instructions: 24,
        context_done_memory: 28,
        context_budget_stop: 29,
        fast_tag: 0,
        fast_flags: 4,
        fast_host: 8,
        fast_generation: 12,
        fast_physical: 16,
    };

    struct Rng(u32);

    impl Rng {
        fn next(&mut self) -> u32 {
            self.0 ^= self.0 << 13;
            self.0 ^= self.0 >> 17;
            self.0 ^= self.0 << 5;
            self.0
        }

        fn below(&mut self, bound: u32) -> u32 {
            self.next() % bound
        }
    }

    #[derive(Debug, PartialEq)]
    struct Outcome {
        next_pc: u32,
        registers: [u32; 32],
        page: Vec<u8>,
        cycles: u64,
        instructions: u32,
        memory: u8,
        generation: u64,
        effectful: u64,
    }

    struct Case {
        instructions: Vec<BlockInstruction>,
        leaders: Vec<u32>,
        entry: u32,
        registers: [u32; 32],
        page: Vec<u8>,
        limit: u64,
        code_page: u32,
        /// `None`: every access goes to the helper.
        mapped: bool,
    }

    fn native(case: &Case) -> Outcome {
        let mut backend = Backend::new().unwrap();
        let (function, _) = backend
            .compile_region(0, &case.instructions, &case.leaders, case.code_page)
            .unwrap();
        let mut page = case.page.clone();
        let (mut generation, mut effectful) = (5u64, 9u64);
        let mut fast = vec![FAST_EMPTY; FAST_SLOTS];
        if case.mapped {
            fast[(DATA >> 12) as usize] = FastPage {
                tag: DATA >> 12,
                flags: FAST_READ | FAST_WRITE,
                host: page.as_mut_ptr(),
                generation: &mut generation,
                physical: DATA,
                _pad: 0,
            };
        }
        let mut registers = case.registers;
        let mut context = BatchContext {
            fast: fast.as_mut_ptr(),
            effectful: &mut effectful,
            cycle_limit: case.limit,
            done_cycles: 0,
            done_instructions: 0,
            done_memory: 0,
            budget_stop: 0,
            relaxed: true,
            cpu: std::ptr::null_mut(),
            instructions: case.instructions.as_ptr(),
            executed: None,
            deferred: 0,
            stamp: None,
            panic: None,
        };
        let next_pc = unsafe { function(registers.as_mut_ptr(), case.entry, &mut context) };
        let outcome = Outcome {
            next_pc,
            registers,
            cycles: context.done_cycles,
            instructions: context.done_instructions,
            memory: context.done_memory,
            generation,
            effectful,
            page,
        };
        unsafe { backend.free() };
        outcome
    }

    /// `helper(call) -> status` stands in for `batch_memory`.
    fn wasm(
        engine: &Engine,
        case: &Case,
        helper: impl Fn(&mut [u8], u32, u32) -> u32 + Send + Sync + 'static,
    ) -> Outcome {
        let bytes = emit_region(&case.instructions, &case.leaders, case.code_page, &LAYOUT);
        let module = WasmModule::new(engine, &bytes).expect("valid module");
        let mut store = Store::new(engine, ());
        let memory = Memory::new(&mut store, MemoryType::new(1, None)).unwrap();
        let table_type = TableType::new(RefType::FUNCREF, 1, None);
        let table = Table::new(&mut store, table_type, Ref::Func(None)).unwrap();
        let i32s = || std::iter::repeat_n(ValType::I32, 3);
        let kind = FuncType::new(engine, i32s(), [ValType::I32]);
        let function = Func::new(&mut store, kind, move |mut caller: Caller<'_, ()>, args, out| {
            assert_eq!(args[0].unwrap_i32(), WASM_CONTEXT as i32);
            let index = args[1].unwrap_i32() as u32;
            let cycles = args[2].unwrap_i32() as u32;
            let status = helper(memory.data_mut(&mut caller), index, cycles);
            out[0] = Val::I32(status as i32);
            Ok(())
        });
        table.set(&mut store, 0, Ref::Func(Some(function))).unwrap();

        let data = memory.data_mut(&mut store);
        let mut put = |at: u32, bytes: &[u8]| {
            data[at as usize..at as usize + bytes.len()].copy_from_slice(bytes)
        };
        for (n, value) in case.registers.iter().enumerate() {
            put(WASM_REGISTERS + n as u32 * 4, &value.to_le_bytes());
        }
        put(WASM_CONTEXT, &WASM_TABLE.to_le_bytes());
        put(WASM_CONTEXT + 4, &(WASM_COUNTERS + 8).to_le_bytes());
        put(WASM_CONTEXT + 8, &case.limit.to_le_bytes());
        put(WASM_COUNTERS, &5u64.to_le_bytes());
        put(WASM_COUNTERS + 8, &9u64.to_le_bytes());
        for slot in 0..FAST_SLOTS as u32 {
            put(WASM_TABLE + slot * 32, &u32::MAX.to_le_bytes());
        }
        if case.mapped {
            let slot = WASM_TABLE + (DATA >> 12) * 32;
            let flags = FAST_READ | FAST_WRITE;
            for (n, word) in [DATA >> 12, flags, WASM_PAGE, WASM_COUNTERS, DATA]
                .iter()
                .enumerate()
            {
                put(slot + n as u32 * 4, &word.to_le_bytes());
            }
        }
        put(WASM_PAGE, &case.page);

        let instance = Instance::new(&mut store, &module, &[memory.into(), table.into()]).unwrap();
        let run = instance
            .get_typed_func::<(u32, u32, u32), u32>(&mut store, "f")
            .unwrap();
        let next_pc = run
            .call(&mut store, (WASM_REGISTERS, case.entry, WASM_CONTEXT))
            .unwrap();
        let data = memory.data(&store);
        let word = |at: u32| {
            u32::from_le_bytes(data[at as usize..at as usize + 4].try_into().unwrap())
        };
        Outcome {
            next_pc,
            registers: std::array::from_fn(|n| word(WASM_REGISTERS + n as u32 * 4)),
            page: data[WASM_PAGE as usize..WASM_PAGE as usize + 4096].to_vec(),
            cycles: u64::from(word(WASM_CONTEXT + 16)),
            instructions: word(WASM_CONTEXT + 24),
            memory: data[WASM_CONTEXT as usize + 28],
            generation: u64::from(word(WASM_COUNTERS)),
            effectful: u64::from(word(WASM_COUNTERS + 8)),
        }
    }

    /// r30 is the data pointer and r0 the zero register; neither is written.
    fn random_instruction(rng: &mut Rng, position: i32, length: i32) -> Instruction {
        use Instruction::*;
        let rd = rng.below(12) as u8;
        let rs1 = rng.below(12) as u8;
        let rs2 = rng.below(12) as u8;
        let imm = rng.next() as u16;
        let offset = (rng.below(4090) as i16) & !(rng.below(4) as i16);
        // Byte offset from the next instruction to one in the program.
        let branch = ((rng.below(length as u32) as i32 - position - 1) * 4) as i16;
        let base = 30;
        match rng.below(34) {
            0 => Add { rd, rs1, rs2 },
            1 => Sub { rd, rs1, rs2 },
            2 => And { rd, rs1, rs2 },
            3 => Or { rd, rs1, rs2 },
            4 => Xor { rd, rs1, rs2 },
            5 => Slt { rd, rs1, rs2 },
            6 => Sltu { rd, rs1, rs2 },
            7 => Sll { rd, rs1, rs2 },
            8 => Sla { rd, rs1, rs2 },
            9 => Srl { rd, rs1, rs2 },
            10 => Sra { rd, rs1, rs2 },
            11 => Mul { rd, rs1, rs2 },
            12 => Mulh { rd, rs1, rs2 },
            13 | 14 => Div { rd, rs1, rs2 },
            15 => Divu { rd, rs1, rs2 },
            16 | 17 => Mod { rd, rs1, rs2 },
            18 | 19 => Addi { rd, rs1, imm: imm as i16 },
            20 => Ldil { rd, imm },
            21 => Ldih { rd, imm },
            22 => Ld { rd, base, offset },
            23 => Ldh { rd, base, offset },
            24 => Ldb { rd, base, offset },
            25 => St { rd, base, offset },
            26 => Sth { rd, base, offset },
            27 => Stb { rd, base, offset },
            28 | 29 => Beq { rs1, rs2, offset: branch },
            30 | 31 => Bne { rs1, rs2, offset: branch },
            32 => Cpuid,
            _ => Jalr { rd },
        }
    }

    /// Leaders as `discover_region` reports them, entry 0 first.
    fn leaders(instructions: &[BlockInstruction]) -> Vec<u32> {
        let mut leaders = vec![0];
        for index in 1..instructions.len() {
            let pc = instructions[index].pc;
            let targeted = instructions.iter().any(|item| match item.instruction {
                Instruction::Beq { offset, .. } | Instruction::Bne { offset, .. } => {
                    Cpu::branch_target(item.pc + 4, offset) == pc
                }
                _ => false,
            });
            if targeted || ends_block(instructions[index - 1].instruction) {
                leaders.push(index as u32);
            }
        }
        leaders
    }

    #[test]
    fn regions_match_cranelift() {
        let engine = Engine::default();
        let mut rng = Rng(0x1234_5678);
        let interesting = [0, 1, u32::MAX, 0x8000_0000, 0x7FFF_FFFF, 31, 32, 0xFFFF];
        let mut stopped_in_own_page = 0;
        for round in 0..400 {
            let length = 2 + rng.below(30) as i32;
            let instructions: Vec<_> = (0..length)
                .map(|n| BlockInstruction {
                    pc: CODE + n as u32 * 4,
                    instruction: random_instruction(&mut rng, n, length),
                })
                .collect();
            let leaders = leaders(&instructions);
            let mut registers: [u32; 32] = std::array::from_fn(|_| {
                if rng.below(2) == 0 {
                    interesting[rng.below(8) as usize]
                } else {
                    rng.next()
                }
            });
            registers[0] = 0;
            registers[30] = DATA;
            let case = Case {
                entry: rng.below(leaders.len() as u32),
                instructions,
                leaders,
                registers,
                page: (0..4096).map(|_| rng.next() as u8).collect(),
                limit: u64::from(rng.below(300)),
                code_page: if round % 4 == 0 { DATA } else { CODE },
                mapped: true,
            };
            let expected = native(&case);
            let actual = wasm(&engine, &case, |_, _, _| panic!("no helper call expected"));
            assert_eq!(actual, expected, "round {round}: {:?}", {
                case.instructions
                    .iter()
                    .map(|item| item.instruction)
                    .collect::<Vec<_>>()
            });
            stopped_in_own_page +=
                u32::from(case.code_page == DATA && actual.generation == 6);
        }
        assert!(stopped_in_own_page > 0);
    }

    #[test]
    fn helper_sees_registers_and_stops_the_region() {
        use Instruction::*;
        let engine = Engine::default();
        let list = [
            Addi { rd: 5, rs1: 5, imm: 1 },
            Ld { rd: 6, base: 30, offset: 8 },
            Addi { rd: 7, rs1: 6, imm: 1 },
            Beq { rs1: 0, rs2: 0, offset: -16 },
        ];
        let case = Case {
            instructions: list
                .iter()
                .enumerate()
                .map(|(n, &instruction)| BlockInstruction {
                    pc: CODE + n as u32 * 4,
                    instruction,
                })
                .collect(),
            leaders: vec![0],
            entry: 0,
            registers: std::array::from_fn(|n| if n == 30 { DATA } else { 0 }),
            page: vec![0; 4096],
            limit: 200,
            code_page: CODE,
            mapped: false,
        };
        let before = latency(list[0]) as u32;
        let load = latency(list[1]) as u32;
        let total: u32 = list.iter().map(|&i| latency(i) as u32).sum();
        // (status, next pc, instructions, cycles, r7, memory)
        for (status, pc, count, cycles, r7, memory) in [
            // The access completed: finish the block, then leave before the next.
            (BATCH_CONTINUE, CODE, 4, total, 0x78, 1),
            (BATCH_STOP_AFTER, CODE + 8, 2, before + load, 0, 1),
            (BATCH_STOP_BEFORE, CODE + 4, 1, before, 0, 0),
        ] {
            let outcome = wasm(&engine, &case, move |data, index, cycles| {
                assert_eq!((index, cycles), (1, before + load));
                let r5 = WASM_REGISTERS as usize + 20;
                assert_eq!(data[r5], 1, "registers are flushed before the call");
                if status != BATCH_STOP_BEFORE {
                    data[r5 + 4] = 0x77;
                }
                status
            });
            assert_eq!(outcome.next_pc, pc);
            assert_eq!(outcome.instructions, count);
            assert_eq!(outcome.cycles, u64::from(cycles));
            assert_eq!(outcome.registers[7], r7);
            assert_eq!(outcome.memory, memory);
        }
    }

    #[test]
    fn discovered_regions_validate() {
        // A real encoding through `discover_region`, entry in the middle.
        let mut bus = Bus::new();
        connect_ram_with_size(&mut bus, 0x10000);
        bus.enable_instruction_cache_tracking();
        let (instructions, leaders) = discover_region(&bus, CODE + 16, CODE + 16, &[]);
        let bytes = emit_region(&instructions, &leaders, CODE, &LAYOUT);
        WasmModule::new(&Engine::default(), bytes).expect("valid module");
    }
}
