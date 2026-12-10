//! Extension a: atomic read-modify-write instructions and `FENCE`
//! (doc/spec_CPU.md section 4.9). Shared by every CPU engine.
//!
//! Every engine executes memory accesses in order on one core, so the read and
//! the write of one instruction happen back to back and `FENCE` has no effect.

use crate::bus::Bus;
use crate::cpu_fpu::EXTR_OPCODE;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum AtomicOp {
    Cas,
    Swap,
    Add,
    Fence,
}

impl AtomicOp {
    /// Number of source registers: `rs1`, `rs2`, `rs3` in that order.
    pub fn sources(self) -> u8 {
        match self {
            Self::Cas => 3,
            Self::Swap | Self::Add => 2,
            Self::Fence => 0,
        }
    }

    pub fn mnemonic(self) -> &'static str {
        match self {
            Self::Cas => "CAS",
            Self::Swap => "ASWAP",
            Self::Add => "AADD",
            Self::Fence => "FENCE",
        }
    }
}

/// A decoded Extension a instruction. Unused register fields are R0.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct AtomicInstruction {
    pub op: AtomicOp,
    pub rd: u8,
    pub rs1: u8,
    pub rs2: u8,
    pub rs3: u8,
}

impl AtomicInstruction {
    /// Decode `[0x39][op2:6][rd:5][rs1:5][rs2:5][rs3:5]`. `None` is not an
    /// instruction of this extension: another `op2` or a nonzero unused field.
    pub fn decode(raw: u32) -> Option<Self> {
        if raw >> 26 != EXTR_OPCODE {
            return None;
        }
        let op = match (raw >> 20) & 0x3F {
            0x20 => AtomicOp::Cas,
            0x21 => AtomicOp::Swap,
            0x22 => AtomicOp::Add,
            0x2F => AtomicOp::Fence,
            _ => return None,
        };
        let field = |shift: u32| ((raw >> shift) & 0x1F) as u8;
        let insn = Self {
            op,
            rd: field(15),
            rs1: field(10),
            rs2: field(5),
            rs3: field(0),
        };
        let used = match op {
            AtomicOp::Cas => true,
            AtomicOp::Swap | AtomicOp::Add => insn.rs3 == 0,
            AtomicOp::Fence => raw & 0x000F_FFFF == 0,
        };
        used.then_some(insn)
    }

    /// Cycles from issue to commit on the Cached and JIT CPUs: the read and
    /// the write for `CAS` and `A*`.
    pub fn latency(self) -> u32 {
        if self.op == AtomicOp::Fence { 1 } else { 2 }
    }

    pub fn format(self) -> String {
        let Self {
            op,
            rd,
            rs1,
            rs2,
            rs3,
        } = self;
        let name = op.mnemonic();
        match op {
            AtomicOp::Cas => format!("{name} R{rd}, [R{rs1}], R{rs2}, R{rs3}"),
            AtomicOp::Swap | AtomicOp::Add => format!("{name} R{rd}, [R{rs1}], R{rs2}"),
            AtomicOp::Fence => name.to_string(),
        }
    }
}

/// The memory access of `CAS` or `A*` at the checked physical address `pa`.
/// `b` and `c` are the values of `rs2` and `rs3`. Returns the old word and
/// whether memory was written.
pub fn access(bus: &mut Bus, op: AtomicOp, pa: u32, b: u32, c: u32) -> (u32, bool) {
    let old = bus.read_u32_be(pa);
    let new = match op {
        AtomicOp::Cas => (old == b).then_some(c),
        AtomicOp::Swap => Some(b),
        AtomicOp::Add => Some(old.wrapping_add(b)),
        AtomicOp::Fence => None,
    };
    if let Some(value) = new {
        bus.write_u32_be(pa, value);
    }
    (old, new.is_some())
}
