//! VPU v2 shader programs (doc/spec_VPU.md §11): decoding, the static check of
//! `SHADER_UPLOAD`, and the reference interpreter. The interpreter runs four
//! lanes at once (a 2x2 pixel quad for the FS, up to four vertices for the VS)
//! so texture LOD can use the differences between neighbouring lanes.

use super::fmath;

pub const LANES: usize = 4;
/// Four components, each holding every lane.
pub type Reg = [[f32; LANES]; 4];

pub const VS_MAX_INSTRUCTIONS: usize = 128;
pub const FS_MAX_INSTRUCTIONS: usize = 64;
pub const FS_MAX_TEX: usize = 8;
/// VSIv2 static and worst-case executed limits (spec §11.14).
pub const VSI2_VS_MAX_INSTRUCTIONS: usize = 256;
pub const VSI2_FS_MAX_INSTRUCTIONS: usize = 128;
pub const VSI2_VS_MAX_EXECUTED: u64 = 4096;
pub const VSI2_FS_MAX_EXECUTED: u64 = 1024;
pub const VSI2_MAX_TEX_EXECUTED: u64 = 32;
pub const VSI2_MAX_NESTING: usize = 8;
pub const VSI2_MAX_LOOP_NESTING: usize = 4;
pub const CONSTANTS: usize = 256;
pub const SAMPLERS: usize = 4;
pub const VARYINGS: usize = 8;
pub const ATTRIBUTES: usize = 16;
const TEMPS: usize = 16;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Stage {
    Vertex,
    Fragment,
}

/// FS arithmetic precision (`SHADER_UPLOAD` stage word bits 7:4).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Precision {
    Fp32,
    Fp16,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(u8)]
pub enum Op {
    Nop = 0x00,
    Mov = 0x01,
    Add = 0x02,
    Mul = 0x03,
    Mad = 0x04,
    Dp3 = 0x05,
    Dp4 = 0x06,
    Min = 0x07,
    Max = 0x08,
    Slt = 0x09,
    Sge = 0x0a,
    Cmp = 0x0b,
    Frc = 0x0c,
    Flr = 0x0d,
    Rcp = 0x0e,
    Rsq = 0x0f,
    Ex2 = 0x10,
    Lg2 = 0x11,
    /// Indexed constant load (VSIv2).
    Ldc = 0x12,
    // Structured control flow (VSIv2, spec §11.14).
    If = 0x30,
    Else = 0x31,
    Endif = 0x32,
    Loop = 0x33,
    Endloop = 0x34,
    Brk = 0x35,
    Cont = 0x36,
    Tex = 0x20,
    Kil = 0x21,
    Txb = 0x22,
    Txl = 0x23,
    // Packed FP16 (v2.1, spec §11.12).
    Pmov = 0x40,
    Padd = 0x41,
    Pmul = 0x42,
    Pmad = 0x43,
    Pmin = 0x44,
    Pmax = 0x45,
    Pcmp = 0x46,
    Pslt = 0x47,
    Pkh = 0x48,
    Uph0 = 0x49,
    Uph1 = 0x4a,
    // 8-bit fixed-point colour arithmetic (v2.1, spec §11.13).
    Pk8 = 0x50,
    Up8 = 0x51,
    Mul8 = 0x52,
    Add8 = 0x53,
    Sub8 = 0x54,
    Min8 = 0x55,
    Max8 = 0x56,
    Lrp8 = 0x57,
    Mad8 = 0x58,
    Spa8 = 0x59,
    Tex8 = 0x5a,
    End = 0x3f,
}

impl Op {
    fn decode(byte: u8) -> Option<Self> {
        use Op::*;
        Some(match byte {
            0x00 => Nop,
            0x01 => Mov,
            0x02 => Add,
            0x03 => Mul,
            0x04 => Mad,
            0x05 => Dp3,
            0x06 => Dp4,
            0x07 => Min,
            0x08 => Max,
            0x09 => Slt,
            0x0a => Sge,
            0x0b => Cmp,
            0x0c => Frc,
            0x0d => Flr,
            0x0e => Rcp,
            0x0f => Rsq,
            0x10 => Ex2,
            0x11 => Lg2,
            0x12 => Ldc,
            0x30 => If,
            0x31 => Else,
            0x32 => Endif,
            0x33 => Loop,
            0x34 => Endloop,
            0x35 => Brk,
            0x36 => Cont,
            0x20 => Tex,
            0x21 => Kil,
            0x22 => Txb,
            0x23 => Txl,
            0x40 => Pmov,
            0x41 => Padd,
            0x42 => Pmul,
            0x43 => Pmad,
            0x44 => Pmin,
            0x45 => Pmax,
            0x46 => Pcmp,
            0x47 => Pslt,
            0x48 => Pkh,
            0x49 => Uph0,
            0x4a => Uph1,
            0x50 => Pk8,
            0x51 => Up8,
            0x52 => Mul8,
            0x53 => Add8,
            0x54 => Sub8,
            0x55 => Min8,
            0x56 => Max8,
            0x57 => Lrp8,
            0x58 => Mad8,
            0x59 => Spa8,
            0x5a => Tex8,
            0x3f => End,
            _ => return None,
        })
    }

    /// Number of source operands (the maximum for control ops, whose actual
    /// count is `Instr::sources`).
    pub(crate) fn sources(self) -> usize {
        use Op::*;
        match self {
            Nop | End | Else | Endif | Endloop => 0,
            Mov | Frc | Flr | Rcp | Rsq | Ex2 | Lg2 | Tex | Kil | Txb | Txl | Pmov | Uph0 | Uph1
            | Pk8 | Up8 | Spa8 | Tex8 | Loop => 1,
            Mad | Cmp | Pmad | Pcmp | Lrp8 | Mad8 => 3,
            _ => 2,
        }
    }

    pub fn has_dst(self) -> bool {
        !matches!(self, Op::Nop | Op::End | Op::Kil) && !self.is_control()
    }

    /// VSIv2 structured control flow.
    pub fn is_control(self) -> bool {
        (0x30..=0x36).contains(&(self as u8))
    }

    /// Opcodes that exist only from VSIv2.
    pub fn is_vsi2(self) -> bool {
        self.is_control() || self == Op::Ldc
    }

    pub fn is_texture(self) -> bool {
        matches!(self, Op::Tex | Op::Txb | Op::Txl | Op::Tex8)
    }

    /// Packed binary16 pairs (v2.1 §11.12).
    pub fn is_packed(self) -> bool {
        (0x40..=0x4a).contains(&(self as u8))
    }

    /// 8-bit RGBA arithmetic (v2.1 §11.13).
    pub fn is_color8(self) -> bool {
        (0x50..=0x5a).contains(&(self as u8))
    }

    /// Colour-8 and packed instructions interpret raw register bits, so the
    /// FP16 program precision does not round their sources or results.
    pub fn uses_raw_bits(self) -> bool {
        self.is_packed() || self.is_color8()
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Bank {
    Input = 0,
    Const = 1,
    Temp = 2,
    Output = 3,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Src {
    pub bank: Bank,
    pub index: u8,
    pub swizzle: [u8; 4],
    pub negate: bool,
    pub abs: bool,
}

/// Condition of `IF`, `BRK` and `CONT` (`W0[23:21]`).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Cond {
    Always = 0,
    Lt = 1,
    Ge = 2,
    Eq = 3,
    Ne = 4,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Instr {
    pub op: Op,
    pub dst_bank: Bank,
    pub dst_index: u8,
    /// bit 0 = x ... bit 3 = w (the encoding stores x in bit 3).
    pub mask: u8,
    pub saturate: bool,
    pub sampler: u8,
    /// H flag (`W0[4]`, v2.1 §11.11): round the sources and the result to FP16.
    pub half: bool,
    pub src: [Src; 3],
    pub cond: Cond,
    /// `LOOP`: the immediate maximum iteration count.
    pub max: u8,
    /// `LOOP`: the count comes from `src[0].x`.
    pub count_src: bool,
}

#[derive(Clone, Debug)]
pub struct Program {
    /// Shader ISA version: 1 (VSIv1) or 2 (VSIv2).
    pub isa: u8,
    pub stage: Stage,
    pub precision: Precision,
    pub code: Vec<Instr>,
    /// Worst-case executed instructions (`code.len()` for VSIv1), for timing.
    pub cost: u64,
    /// FS writes `o1` (depth).
    pub writes_depth: bool,
    pub kills: bool,
    /// Input registers the program reads (bit n = `vn`).
    pub inputs_read: u16,
    /// Output registers the program writes (bit n = `on`).
    pub outputs_written: u16,
    /// Sampler units the program uses (bit n = unit n).
    pub samplers_used: u8,
}

fn bank(bits: u32) -> Bank {
    match bits & 3 {
        0 => Bank::Input,
        1 => Bank::Const,
        2 => Bank::Temp,
        _ => Bank::Output,
    }
}

fn decode_src(word: u32) -> Option<Src> {
    if word & 0xfff != 0 {
        return None;
    }
    let sw = (word >> 14) & 0xff;
    Some(Src {
        bank: bank(word >> 30),
        index: ((word >> 22) & 0xff) as u8,
        swizzle: [(sw >> 6) as u8 & 3, (sw >> 4) as u8 & 3, (sw >> 2) as u8 & 3, sw as u8 & 3],
        negate: word & (1 << 13) != 0,
        abs: word & (1 << 12) != 0,
    })
}

/// An open block during validation.
enum Block {
    If { else_seen: bool },
    /// Execution multiplier outside the loop.
    Loop { outer: u64 },
}

/// Decodes and statically checks a program (`SHADER_UPLOAD`). `stage_word` is
/// bits 3:0 stage, bits 7:4 precision, bits 11:8 ISA (0 = VSIv1, 1 = VSIv2),
/// other bits zero. Any violation rejects
/// the whole program (spec §11.3).
pub fn decode(stage_word: u32, words: &[u32]) -> Result<Program, &'static str> {
    decode_at(stage_word, words, &mut None)
}

/// `decode` that also reports where it failed: `at` is the index of the
/// offending instruction, or `None` when the error is about the whole program.
pub fn decode_at(stage_word: u32, words: &[u32], at: &mut Option<usize>) -> Result<Program, &'static str> {
    *at = None;
    if stage_word & !0xfff != 0 {
        return Err("reserved stage bits");
    }
    let stage = match stage_word & 0xf {
        0 => Stage::Vertex,
        1 => Stage::Fragment,
        _ => return Err("stage"),
    };
    let precision = match (stage_word >> 4) & 0xf {
        0 => Precision::Fp32,
        1 => Precision::Fp16,
        _ => return Err("precision"),
    };
    let isa = match (stage_word >> 8) & 0xf {
        0 => 1u8,
        1 => 2,
        _ => return Err("ISA version"),
    };
    if words.is_empty() || words.len() % 4 != 0 {
        return Err("length");
    }
    let count = words.len() / 4;
    let (limit, inputs, outputs) = match stage {
        Stage::Vertex => (VS_MAX_INSTRUCTIONS, ATTRIBUTES, 1 + VARYINGS),
        Stage::Fragment => (FS_MAX_INSTRUCTIONS, 1 + VARYINGS, 2),
    };
    let limit = match (isa, stage) {
        (1, _) => limit,
        (_, Stage::Vertex) => VSI2_VS_MAX_INSTRUCTIONS,
        (_, Stage::Fragment) => VSI2_FS_MAX_INSTRUCTIONS,
    };
    if count > limit {
        return Err("too many instructions");
    }
    let mut program = Program {
        isa,
        stage,
        precision,
        code: Vec::with_capacity(count),
        cost: 0,
        writes_depth: false,
        kills: false,
        inputs_read: 0,
        outputs_written: 0,
        samplers_used: 0,
    };
    let mut o0_mask = 0u8;
    let mut tex = 0;
    let mut blocks: Vec<Block> = Vec::new();
    // Worst-case executions of the current instruction, and the totals.
    let (mut times, mut executed, mut tex_executed) = (1u64, 0u64, 0u64);
    for (n, w) in words.chunks_exact(4).enumerate() {
        *at = Some(n);
        let op = Op::decode((w[0] >> 24) as u8).ok_or("opcode")?;
        if op == Op::End && n != count - 1 {
            return Err("END must be last");
        }
        if w[0] & 0xf != 0 {
            return Err("reserved bits");
        }
        let half = w[0] & (1 << 4) != 0;
        if half && (op.uses_raw_bits() || op.is_control() || matches!(op, Op::Nop | Op::End)) {
            return Err("H flag on a packed, colour-8, control, NOP or END op");
        }
        if op.is_vsi2() && isa < 2 {
            return Err("VSIv2 instruction in a VSIv1 program");
        }
        executed += times;
        if op.is_texture() {
            tex_executed += times;
        }
        let fragment_only = op.is_texture() || op == Op::Kil || op.is_color8();
        if fragment_only && stage != Stage::Fragment {
            return Err("FS-only instruction");
        }
        let sampler = ((w[0] >> 5) & 0xf) as u8;
        if op.is_texture() {
            if sampler as usize >= SAMPLERS {
                return Err("sampler");
            }
            tex += 1;
            program.samplers_used |= 1 << sampler;
        } else if sampler != 0 {
            return Err("sampler field");
        }
        let dst_bank = bank(w[0] >> 22);
        let dst_index = ((w[0] >> 14) & 0xff) as u8;
        let enc_mask = ((w[0] >> 10) & 0xf) as u8;
        let mask = (enc_mask >> 3 & 1) | (enc_mask >> 1 & 2) | (enc_mask << 1 & 4) | (enc_mask << 3 & 8);
        let saturate = w[0] & (1 << 9) != 0;
        if op.has_dst() {
            let output_allowed = match op {
                Op::Up8 | Op::Uph0 | Op::Uph1 => true,
                _ if op.uses_raw_bits() => false,
                _ => true,
            };
            match dst_bank {
                Bank::Temp if (dst_index as usize) < TEMPS => {}
                Bank::Output if output_allowed && (dst_index as usize) < outputs => {
                    program.outputs_written |= 1 << dst_index;
                    if dst_index == 0 {
                        o0_mask |= mask;
                    }
                    if stage == Stage::Fragment && dst_index == 1 {
                        program.writes_depth = true;
                    }
                }
                _ => return Err("destination"),
            }
        } else {
            let allowed = match op {
                Op::If | Op::Brk | Op::Cont => 0x00e0_0000,
                Op::Loop => 0x00ff_8000,
                _ => 0,
            };
            if w[0] & 0x00ff_ffe0 & !allowed != 0 {
                return Err("destination of a no-destination op");
            }
        }
        let cond = match op {
            Op::If | Op::Brk | Op::Cont => match (w[0] >> 21) & 7 {
                0 if op != Op::If => Cond::Always,
                1 => Cond::Lt,
                2 => Cond::Ge,
                3 => Cond::Eq,
                4 => Cond::Ne,
                _ => return Err("condition"),
            },
            _ => Cond::Always,
        };
        let max = if op == Op::Loop { ((w[0] >> 16) & 0xff) as u8 } else { 0 };
        let count_src = op == Op::Loop && w[0] & (1 << 15) != 0;
        let sources = match op {
            Op::Brk | Op::Cont if cond == Cond::Always => 0,
            Op::Loop => usize::from(count_src),
            _ => op.sources(),
        };
        match op {
            Op::If | Op::Loop => {
                if blocks.len() == VSI2_MAX_NESTING {
                    return Err("nesting too deep");
                }
                if op == Op::If {
                    blocks.push(Block::If { else_seen: false });
                } else {
                    if max == 0 {
                        return Err("LOOP maximum is 0");
                    }
                    let loops = blocks.iter().filter(|b| matches!(b, Block::Loop { .. })).count();
                    if loops == VSI2_MAX_LOOP_NESTING {
                        return Err("loop nesting too deep");
                    }
                    blocks.push(Block::Loop { outer: times });
                    times *= u64::from(max);
                }
            }
            Op::Else => match blocks.last_mut() {
                Some(Block::If { else_seen }) if !*else_seen => *else_seen = true,
                _ => return Err("ELSE without IF"),
            },
            Op::Endif => {
                if !matches!(blocks.pop(), Some(Block::If { .. })) {
                    return Err("ENDIF without IF");
                }
            }
            Op::Endloop => match blocks.pop() {
                Some(Block::Loop { outer }) => times = outer,
                _ => return Err("ENDLOOP without LOOP"),
            },
            Op::Brk | Op::Cont => {
                if !blocks.iter().any(|b| matches!(b, Block::Loop { .. })) {
                    return Err("BRK or CONT outside a loop");
                }
            }
            Op::End if !blocks.is_empty() => return Err("END inside a block"),
            _ => {}
        }
        if op.is_color8() && (saturate || w[1] & (1 << 13) != 0 || w[1] & (1 << 12) != 0) {
            return Err("colour-8 op with saturate, abs or negate");
        }
        if op.is_color8() && op.sources() > 1 {
            for k in 0..op.sources() {
                if w[1 + k] & (1 << 13 | 1 << 12) != 0 {
                    return Err("colour-8 op with abs or negate");
                }
            }
        }
        let mut src = [Src { bank: Bank::Input, index: 0, swizzle: [0; 4], negate: false, abs: false }; 3];
        for k in 0..3 {
            if k >= sources {
                if w[1 + k] != 0 {
                    return Err("unused source");
                }
                continue;
            }
            let s = decode_src(w[1 + k]).ok_or("source reserved bits")?;
            let ok = match s.bank {
                Bank::Input => (s.index as usize) < inputs,
                Bank::Const => true,
                Bank::Temp => (s.index as usize) < TEMPS,
                Bank::Output => false,
            };
            if !ok || (op == Op::Ldc && k == 0 && s.bank != Bank::Const) {
                return Err("source register");
            }
            if s.bank == Bank::Input {
                program.inputs_read |= 1 << s.index;
            }
            src[k] = s;
        }
        if op == Op::Kil {
            program.kills = true;
        }
        program.code.push(Instr { op, dst_bank, dst_index, mask, saturate, sampler, half, src, cond, max, count_src });
    }
    *at = None;
    if !blocks.is_empty() {
        return Err("unclosed block");
    }
    program.cost = executed;
    if isa >= 2 {
        let limit = match stage {
            Stage::Vertex => VSI2_VS_MAX_EXECUTED,
            Stage::Fragment => VSI2_FS_MAX_EXECUTED,
        };
        if executed > limit {
            return Err("too many executed instructions");
        }
        if tex_executed > VSI2_MAX_TEX_EXECUTED {
            return Err("too many executed texture instructions");
        }
    }
    if tex > FS_MAX_TEX {
        return Err("too many texture instructions");
    }
    if o0_mask != 0xf {
        return Err("o0 not fully written");
    }
    Ok(program)
}

/// How a texture instruction picks its level of detail.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LodMode {
    /// From the quad's coordinate differences (TEX), plus `bias` per lane (TXB).
    Auto,
    Bias,
    /// `s0.w` per lane (TXL).
    Explicit,
}

/// Texture sampling for the FS (implemented by the pipeline).
pub trait Sampling {
    /// Sample unit `unit` at `coords` (component x lane) for the lanes in `live`.
    fn sample(&self, unit: usize, coords: &Reg, lod: LodMode) -> Reg;
    /// `TEX8`: the same sample as 8-bit RGBA words (R in the high byte).
    fn sample8(&self, unit: usize, coords: &Reg, lod: LodMode) -> [u32; LANES];
}

/// Lane state of one invocation group.
pub struct Machine<'a> {
    pub program: &'a Program,
    pub constants: &'a [[f32; 4]; CONSTANTS],
    pub inputs: [Reg; ATTRIBUTES],
    pub outputs: [Reg; 1 + VARYINGS],
    temps: [Reg; TEMPS],
    /// Lanes discarded by KIL.
    pub killed: [bool; LANES],
    /// Instructions each lane executed in the last `run`, for timing.
    pub executed: [u64; LANES],
    /// Lanes that execute the current instruction.
    active: [bool; LANES],
}

/// An open block at run time.
enum Frame {
    If { outer: [bool; LANES], taken: [bool; LANES] },
    Loop {
        outer: [bool; LANES],
        start: usize,
        count: [u32; LANES],
        iteration: u32,
        broken: [bool; LANES],
        continued: [bool; LANES],
    },
}

/// `mask` without the lanes that left the innermost loop's current iteration.
fn alive(frames: &[Frame], mask: [bool; LANES]) -> [bool; LANES] {
    for f in frames.iter().rev() {
        if let Frame::Loop { broken, continued, .. } = f {
            return std::array::from_fn(|l| mask[l] && !broken[l] && !continued[l]);
        }
    }
    mask
}

const ZERO: Reg = [[0.0; LANES]; 4];

impl<'a> Machine<'a> {
    pub fn new(program: &'a Program, constants: &'a [[f32; 4]; CONSTANTS]) -> Self {
        Self {
            program,
            constants,
            inputs: [ZERO; ATTRIBUTES],
            outputs: [ZERO; 1 + VARYINGS],
            temps: [ZERO; TEMPS],
            killed: [false; LANES],
            executed: [0; LANES],
            active: [true; LANES],
        }
    }

    fn fp16(&self) -> bool {
        self.program.precision == Precision::Fp16
    }

    fn read(&self, s: &Src, half: bool) -> Reg {
        let mut out = ZERO;
        for c in 0..4 {
            let from = s.swizzle[c] as usize;
            for lane in 0..LANES {
                let v = match s.bank {
                    Bank::Input => self.inputs[s.index as usize][from][lane],
                    Bank::Const => self.constants[s.index as usize][from],
                    Bank::Temp => self.temps[s.index as usize][from][lane],
                    Bank::Output => 0.0,
                };
                out[c][lane] = self.modify(s, half, v);
            }
        }
        out
    }

    /// DAZ, FP16 rounding, `abs` and `negate` of one source component.
    fn modify(&self, s: &Src, half: bool, v: f32) -> f32 {
        let mut v = fmath::ftz(v);
        if half || (self.fp16() && s.bank != Bank::Temp) {
            v = fmath::round_f16(v);
        }
        if s.abs {
            v = v.abs();
        }
        if s.negate {
            v = -v;
        }
        v
    }

    /// `LDC`: `c[clamp(base + floor(offset.x), 0, 255)]` per lane; NaN offsets are 0.
    fn load_constant(&self, i: &Instr) -> Reg {
        let base = &i.src[0];
        let offset = self.read(&i.src[1], i.half);
        let mut out = ZERO;
        for lane in 0..LANES {
            let index = (offset[0][lane].floor() as i32)
                .saturating_add(i32::from(base.index))
                .clamp(0, CONSTANTS as i32 - 1) as usize;
            for c in 0..4 {
                out[c][lane] = self.modify(base, i.half, self.constants[index][base.swizzle[c] as usize]);
            }
        }
        out
    }

    /// Per-lane result of an `IF`/`BRK`/`CONT` comparison (NaN is true only for NE).
    fn condition(&self, i: &Instr) -> [bool; LANES] {
        if i.cond == Cond::Always {
            return [true; LANES];
        }
        let (a, b) = (self.read(&i.src[0], false), self.read(&i.src[1], false));
        std::array::from_fn(|l| {
            let (x, y) = (a[0][l], b[0][l]);
            match i.cond {
                Cond::Lt => x < y,
                Cond::Ge => x >= y,
                Cond::Eq => x == y,
                _ => x != y,
            }
        })
    }

    /// Updates the lane mask for a control instruction; `pc` already points past it.
    fn control(&mut self, i: &Instr, frames: &mut Vec<Frame>, pc: &mut usize) {
        match i.op {
            Op::If => {
                let taken = self.condition(i);
                let outer = self.active;
                self.active = std::array::from_fn(|l| outer[l] && taken[l]);
                frames.push(Frame::If { outer, taken });
            }
            Op::Else => {
                if let Some(Frame::If { outer, taken }) = frames.last() {
                    let mask = std::array::from_fn(|l| outer[l] && !taken[l]);
                    self.active = alive(frames, mask);
                }
            }
            Op::Endif => {
                if let Some(Frame::If { outer, .. }) = frames.pop() {
                    self.active = alive(frames, outer);
                }
            }
            Op::Loop => {
                let count: [u32; LANES] = if i.count_src {
                    // `as u32` saturates: NaN and negative counts are 0.
                    let s = self.read(&i.src[0], false);
                    std::array::from_fn(|l| (s[0][l].floor() as u32).min(u32::from(i.max)))
                } else {
                    [u32::from(i.max); LANES]
                };
                let outer = self.active;
                self.active = std::array::from_fn(|l| outer[l] && count[l] > 0);
                frames.push(Frame::Loop {
                    outer,
                    start: *pc,
                    count,
                    iteration: 0,
                    broken: [false; LANES],
                    continued: [false; LANES],
                });
            }
            Op::Endloop => {
                if let Some(Frame::Loop { outer, start, count, iteration, broken, continued }) = frames.last_mut() {
                    *iteration += 1;
                    *continued = [false; LANES];
                    self.active = std::array::from_fn(|l| outer[l] && !broken[l] && *iteration < count[l]);
                    if self.active.iter().any(|&a| a) {
                        *pc = *start;
                    } else {
                        let outer = *outer;
                        frames.pop();
                        self.active = alive(frames, outer);
                    }
                }
            }
            Op::Brk | Op::Cont => {
                let taken = self.condition(i);
                let leaving: [bool; LANES] = std::array::from_fn(|l| self.active[l] && taken[l]);
                for f in frames.iter_mut().rev() {
                    if let Frame::Loop { broken, continued, .. } = f {
                        let mask = if i.op == Op::Brk { broken } else { continued };
                        for l in 0..LANES {
                            mask[l] |= leaving[l];
                        }
                        break;
                    }
                }
                for l in 0..LANES {
                    self.active[l] &= !leaving[l];
                }
            }
            _ => {}
        }
    }

    /// Swizzled raw bits, with no floating-point conversion (`v2.1` packed and
    /// colour-8 instructions interpret the word itself).
    fn read_raw(&self, s: &Src) -> Reg {
        let mut out = ZERO;
        for c in 0..4 {
            let from = s.swizzle[c] as usize;
            for lane in 0..LANES {
                let v = match s.bank {
                    Bank::Input => self.inputs[s.index as usize][from][lane],
                    Bank::Const => self.constants[s.index as usize][from],
                    Bank::Temp => self.temps[s.index as usize][from][lane],
                    Bank::Output => 0.0,
                };
                out[c][lane] = v;
            }
        }
        out
    }

    fn write(&mut self, i: &Instr, value: Reg) {
        let fp16 = self.fp16() || i.half;
        let active = self.active;
        let dst = match i.dst_bank {
            Bank::Temp => &mut self.temps[i.dst_index as usize],
            _ => &mut self.outputs[i.dst_index as usize],
        };
        for c in 0..4 {
            if i.mask & (1 << c) == 0 {
                continue;
            }
            for lane in 0..LANES {
                if !active[lane] {
                    continue;
                }
                let mut v = fmath::ftz(value[c][lane]);
                if i.saturate {
                    v = fmath::saturate(v);
                }
                if fp16 {
                    v = fmath::round_f16(v);
                }
                dst[c][lane] = v;
            }
        }
    }

    /// Writes raw words (packed half pairs or RGBA8) without FTZ or FP16.
    fn write_raw(&mut self, i: &Instr, value: Reg) {
        let active = self.active;
        let dst = match i.dst_bank {
            Bank::Temp => &mut self.temps[i.dst_index as usize],
            _ => &mut self.outputs[i.dst_index as usize],
        };
        for c in 0..4 {
            if i.mask & (1 << c) == 0 {
                continue;
            }
            for lane in 0..LANES {
                if active[lane] {
                    dst[c][lane] = value[c][lane];
                }
            }
        }
    }

    /// Run the program to completion. `sampling` is used by FS texture instructions.
    pub fn run(&mut self, sampling: Option<&dyn Sampling>) {
        let program = self.program;
        self.active = [true; LANES];
        self.executed = [0; LANES];
        // VSIv2: lanes that skip an `o1` write keep the interpolated depth.
        if program.isa >= 2 && program.stage == Stage::Fragment && program.writes_depth {
            self.outputs[1][0] = self.inputs[0][2];
        }
        let mut frames = Vec::new();
        let mut pc = 0;
        while let Some(i) = program.code.get(pc) {
            pc += 1;
            for (count, &active) in self.executed.iter_mut().zip(&self.active) {
                *count += u64::from(active);
            }
            if i.op.is_control() {
                self.control(i, &mut frames, &mut pc);
                continue;
            }
            if !self.active.iter().any(|&a| a) {
                continue;
            }
            if i.op.uses_raw_bits() {
                self.run_raw(i, sampling);
                continue;
            }
            let a = |m: &Self| m.read(&i.src[0], i.half);
            let map1 = |m: &Self, f: &dyn Fn(f32) -> f32| {
                let s = a(m);
                let mut r = ZERO;
                for c in 0..4 {
                    for l in 0..LANES {
                        r[c][l] = f(s[c][l]);
                    }
                }
                r
            };
            let map2 = |m: &Self, f: &dyn Fn(f32, f32) -> f32| {
                let (s, t) = (m.read(&i.src[0], i.half), m.read(&i.src[1], i.half));
                let mut r = ZERO;
                for c in 0..4 {
                    for l in 0..LANES {
                        r[c][l] = f(s[c][l], t[c][l]);
                    }
                }
                r
            };
            let scalar = |m: &Self, f: &dyn Fn(f32) -> f32| {
                let s = a(m);
                let mut r = ZERO;
                for l in 0..LANES {
                    let v = f(s[0][l]);
                    for c in 0..4 {
                        r[c][l] = v;
                    }
                }
                r
            };
            let value = match i.op {
                Op::Nop => continue,
                Op::End => break,
                Op::Mov => a(self),
                Op::Add => map2(self, &fmath::add),
                Op::Mul => map2(self, &fmath::mul),
                Op::Mad => {
                    let (s, t, u) = (self.read(&i.src[0], i.half), self.read(&i.src[1], i.half), self.read(&i.src[2], i.half));
                    let mut r = ZERO;
                    for c in 0..4 {
                        for l in 0..LANES {
                            r[c][l] = fmath::mad(s[c][l], t[c][l], u[c][l]);
                        }
                    }
                    r
                }
                Op::Dp3 | Op::Dp4 => {
                    let (s, t) = (self.read(&i.src[0], i.half), self.read(&i.src[1], i.half));
                    let mut r = ZERO;
                    for l in 0..LANES {
                        let v = if i.op == Op::Dp3 {
                            fmath::dot3([s[0][l], s[1][l], s[2][l]], [t[0][l], t[1][l], t[2][l]])
                        } else {
                            fmath::dot4(
                                [s[0][l], s[1][l], s[2][l], s[3][l]],
                                [t[0][l], t[1][l], t[2][l], t[3][l]],
                            )
                        };
                        for c in 0..4 {
                            r[c][l] = v;
                        }
                    }
                    r
                }
                Op::Min => map2(self, &fmath::min),
                Op::Max => map2(self, &fmath::max),
                Op::Slt => map2(self, &|x, y| if x < y { 1.0 } else { 0.0 }),
                Op::Sge => map2(self, &|x, y| if x >= y { 1.0 } else { 0.0 }),
                Op::Cmp => {
                    let (s, t, u) = (self.read(&i.src[0], i.half), self.read(&i.src[1], i.half), self.read(&i.src[2], i.half));
                    let mut r = ZERO;
                    for c in 0..4 {
                        for l in 0..LANES {
                            r[c][l] = if s[c][l] < 0.0 { t[c][l] } else { u[c][l] };
                        }
                    }
                    r
                }
                Op::Ldc => self.load_constant(i),
                Op::Frc => map1(self, &|x| fmath::sub(x, x.floor())),
                Op::Flr => map1(self, &|x| x.floor()),
                Op::Rcp => scalar(self, &fmath::rcp),
                Op::Rsq => scalar(self, &fmath::rsq),
                Op::Ex2 => scalar(self, &fmath::ex2),
                Op::Lg2 => scalar(self, &fmath::lg2),
                Op::Kil => {
                    let s = a(self);
                    for l in 0..LANES {
                        if self.active[l] && (0..4).any(|c| s[c][l] < 0.0) {
                            self.killed[l] = true;
                        }
                    }
                    continue;
                }
                Op::Tex | Op::Txb | Op::Txl => {
                    let coords = a(self);
                    let lod = match i.op {
                        Op::Tex => LodMode::Auto,
                        Op::Txb => LodMode::Bias,
                        _ => LodMode::Explicit,
                    };
                    match sampling {
                        Some(s) => s.sample(i.sampler as usize, &coords, lod),
                        None => ZERO,
                    }
                }
                _ => continue,
            };
            self.write(i, value);
        }
    }

    /// Packed-FP16 and colour-8 instructions: raw register words, no FTZ and no
    /// FP16 program rounding (v2.1 §11.12–11.13).
    fn run_raw(&mut self, i: &Instr, sampling: Option<&dyn Sampling>) {
        let s0 = self.read_raw(&i.src[0]);
        let s1 = if i.op.sources() > 1 { self.read_raw(&i.src[1]) } else { ZERO };
        let s2 = if i.op.sources() > 2 { self.read_raw(&i.src[2]) } else { ZERO };
        let mut out = ZERO;
        if i.op.is_color8() {
            for c in 0..4 {
                for l in 0..LANES {
                    let (a, b, t) = (s0[c][l].to_bits(), s1[c][l].to_bits(), s2[c][l].to_bits());
                    let word = match i.op {
                        Op::Mul8 => bytes2(a, b, |x, y| mul8(x, y)),
                        Op::Add8 => bytes2(a, b, |x, y| (x + y).min(255)),
                        Op::Sub8 => bytes2(a, b, |x, y| x.saturating_sub(y)),
                        Op::Min8 => bytes2(a, b, |x, y| x.min(y)),
                        Op::Max8 => bytes2(a, b, |x, y| x.max(y)),
                        Op::Lrp8 => bytes3(a, b, t, |x, y, z| (mul8(x, z) + mul8(y, 255 - z)).min(255)),
                        Op::Mad8 => bytes3(a, b, t, |x, y, z| (mul8(x, y) + z).min(255)),
                        Op::Spa8 => {
                            let alpha = a & 0xff;
                            alpha * 0x0101_0101
                        }
                        _ => a,
                    };
                    out[c][l] = f32::from_bits(word);
                }
            }
            match i.op {
                Op::Pk8 => {
                    for l in 0..LANES {
                        let word = (0..4).fold(0u32, |w, c| w << 8 | fmath::unorm8(s0[c][l]));
                        for c in 0..4 {
                            out[c][l] = f32::from_bits(word);
                        }
                    }
                }
                Op::Up8 => {
                    for l in 0..LANES {
                        let word = s0[0][l].to_bits();
                        for c in 0..4 {
                            let byte = (word >> (24 - 8 * c)) & 0xff;
                            out[c][l] = byte as f32 / 255.0;
                        }
                    }
                }
                Op::Tex8 => {
                    let lod = LodMode::Auto;
                    let packed = sampling.map(|s| s.sample8(i.sampler as usize, &s0, lod));
                    for l in 0..LANES {
                        let word = packed.map_or(0, |p| p[l]);
                        for c in 0..4 {
                            out[c][l] = f32::from_bits(word);
                        }
                    }
                }
                _ => {}
            }
            self.write_raw(i, out);
            return;
        }
        // Packed binary16: the H flag is always 0, saturate is per half.
        let negate = [i.src[0].negate, i.src[1].negate, i.src[2].negate];
        let abs = [i.src[0].abs, i.src[1].abs, i.src[2].abs];
        let fix = |w: u32, k: usize| {
            let mut w = w;
            if abs[k] {
                w &= 0x7fff_7fff;
            }
            if negate[k] {
                w ^= 0x8000_8000;
            }
            w
        };
        for c in 0..4 {
            for l in 0..LANES {
                let a = fix(s0[c][l].to_bits(), 0);
                let b = fix(s1[c][l].to_bits(), 1);
                let t = fix(s2[c][l].to_bits(), 2);
                let word = match i.op {
                    Op::Pmov => {
                        // A packed read applies DAZ16 to both halves.
                        let daz = |h: u16| if h & 0x7c00 == 0 { h & 0x8000 } else { h };
                        u32::from(daz((a >> 16) as u16)) << 16 | u32::from(daz(a as u16))
                    }
                    Op::Padd => half_pair2(a, b, |x, y| fmath::f64_to_f16_bits(fmath::f16_to_f64_daz(x) + fmath::f16_to_f64_daz(y))),
                    Op::Pmul => half_pair2(a, b, |x, y| fmath::f64_to_f16_bits(fmath::f16_to_f64_daz(x) * fmath::f16_to_f64_daz(y))),
                    Op::Pmad => half_pair3(a, b, t, |x, y, z| {
                        let p = fmath::f64_to_f16_bits(fmath::f16_to_f64_daz(x) * fmath::f16_to_f64_daz(y));
                        fmath::f64_to_f16_bits(fmath::f16_to_f64_daz(p) + fmath::f16_to_f64_daz(z))
                    }),
                    Op::Pmin => half_pair2(a, b, |x, y| {
                        let (fx, fy) = (fmath::f16_to_f64_daz(x), fmath::f16_to_f64_daz(y));
                        if fy < fx || fx.is_nan() { y } else { x }
                    }),
                    Op::Pmax => half_pair2(a, b, |x, y| {
                        let (fx, fy) = (fmath::f16_to_f64_daz(x), fmath::f16_to_f64_daz(y));
                        if fy > fx || fx.is_nan() { y } else { x }
                    }),
                    Op::Pcmp => half_pair3(a, b, t, |x, y, z| {
                        if fmath::f16_to_f64_daz(x) < 0.0 { y } else { z }
                    }),
                    Op::Pslt => half_pair2(a, b, |x, y| {
                        if fmath::f16_to_f64_daz(x) < fmath::f16_to_f64_daz(y) { 0x3c00 } else { 0 }
                    }),
                    Op::Pkh => {
                        let f = |v: f32, k: usize| {
                            let mut v = v;
                            if abs[k] {
                                v = v.abs();
                            }
                            if negate[k] {
                                v = -v;
                            }
                            if i.saturate {
                                v = fmath::saturate(v);
                            }
                            v
                        };
                        let h = |v: f32| fmath::f32_to_f16_bits(v);
                        if c < 2 {
                            let base = 2 * c;
                            ((h(f(s0[base][l], 0)) as u32) << 16) | h(f(s0[base + 1][l], 0)) as u32
                        } else {
                            let base = 2 * (c - 2);
                            ((h(f(s1[base][l], 1)) as u32) << 16) | h(f(s1[base + 1][l], 1)) as u32
                        }
                    }
                    Op::Uph0 | Op::Uph1 => {
                        let base = if i.op == Op::Uph0 { 0 } else { 2 };
                        let mut word = s0[base + c / 2][l].to_bits();
                        if abs[0] {
                            word &= 0x7fff_7fff;
                        }
                        if negate[0] {
                            word ^= 0x8000_8000;
                        }
                        let half = if c % 2 == 0 { (word >> 16) as u16 } else { word as u16 };
                        fmath::f16_to_f32(half).to_bits()
                    }
                    _ => a,
                };
                out[c][l] = f32::from_bits(word);
            }
        }
        if i.saturate && !matches!(i.op, Op::Pkh) {
            for c in 0..4 {
                for l in 0..LANES {
                    if matches!(i.op, Op::Uph0 | Op::Uph1) {
                        out[c][l] = fmath::saturate(out[c][l]);
                        continue;
                    }
                    let word = out[c][l].to_bits();
                    let (hi, lo) = ((word >> 16) as u16, word as u16);
                    let sat = |h: u16| {
                        let v = fmath::f16_to_f32(h);
                        fmath::f32_to_f16_bits(fmath::saturate(v))
                    };
                    out[c][l] = f32::from_bits((sat(hi) as u32) << 16 | sat(lo) as u32);
                }
            }
        }
        self.write_raw(i, out);
    }
}

/// `SET_BLEND`'s 8-bit multiply (spec §11.9), also used by colour-8 ops.
fn mul8(a: u32, b: u32) -> u32 {
    let t = a * b + 128;
    (t + (t >> 8)) >> 8
}

fn bytes2(a: u32, b: u32, f: impl Fn(u32, u32) -> u32) -> u32 {
    let mut out = 0;
    for i in 0..4 {
        let shift = 8 * i;
        out |= (f((a >> shift) & 0xff, (b >> shift) & 0xff) & 0xff) << shift;
    }
    out
}

fn bytes3(a: u32, b: u32, c: u32, f: impl Fn(u32, u32, u32) -> u32) -> u32 {
    let mut out = 0;
    for i in 0..4 {
        let shift = 8 * i;
        out |= (f((a >> shift) & 0xff, (b >> shift) & 0xff, (c >> shift) & 0xff) & 0xff) << shift;
    }
    out
}

fn half_pair2(a: u32, b: u32, f: impl Fn(u16, u16) -> u16) -> u32 {
    let (ahi, alo) = ((a >> 16) as u16, a as u16);
    let (bhi, blo) = ((b >> 16) as u16, b as u16);
    u32::from(f(ahi, bhi)) << 16 | u32::from(f(alo, blo))
}

fn half_pair3(a: u32, b: u32, c: u32, f: impl Fn(u16, u16, u16) -> u16) -> u32 {
    let (ahi, alo) = ((a >> 16) as u16, a as u16);
    let (bhi, blo) = ((b >> 16) as u16, b as u16);
    let (chi, clo) = ((c >> 16) as u16, c as u16);
    u32::from(f(ahi, bhi, chi)) << 16 | u32::from(f(alo, blo, clo))
}

// ---- Encoding helpers (tests, built-in programs) ---------------------------

/// Encodes one instruction. `dst` = (bank, index, xyzw mask with x = bit 0).
pub fn encode(op: Op, dst: (Bank, u8, u8), saturate: bool, sampler: u8, src: &[u32]) -> [u32; 4] {
    encode_h(op, dst, saturate, sampler, false, src)
}

/// Encodes one instruction with the v2.1 H flag (`W0[4]`).
pub fn encode_h(op: Op, dst: (Bank, u8, u8), saturate: bool, sampler: u8, half: bool, src: &[u32]) -> [u32; 4] {
    let m = dst.2;
    let enc_mask = (m & 1) << 3 | (m & 2) << 1 | (m & 4) >> 1 | (m & 8) >> 3;
    let mut w = [0u32; 4];
    w[0] = (op as u32) << 24 | (u32::from(sampler) << 5) | (u32::from(saturate) << 9) | (u32::from(half) << 4);
    if op.has_dst() {
        w[0] |= (dst.0 as u32) << 22 | u32::from(dst.1) << 14 | u32::from(enc_mask) << 10;
    }
    for (k, s) in src.iter().enumerate() {
        w[1 + k] = *s;
    }
    w
}

/// Encodes a VSIv2 control instruction. `max` and the count source apply to
/// `LOOP` only (pass the count as the single source).
pub fn encode_control(op: Op, cond: Cond, max: u8, src: &[u32]) -> [u32; 4] {
    let mut w = [0u32; 4];
    w[0] = (op as u32) << 24;
    match op {
        Op::Loop => w[0] |= u32::from(max) << 16 | u32::from(!src.is_empty()) << 15,
        _ => w[0] |= (cond as u32) << 21,
    }
    for (k, s) in src.iter().enumerate() {
        w[1 + k] = *s;
    }
    w
}

/// A source operand word with the identity swizzle.
pub fn src(bank: Bank, index: u8) -> u32 {
    src_swizzle(bank, index, [0, 1, 2, 3])
}

pub fn src_swizzle(bank: Bank, index: u8, swizzle: [u8; 4]) -> u32 {
    let sw = u32::from(swizzle[0]) << 6 | u32::from(swizzle[1]) << 4 | u32::from(swizzle[2]) << 2 | u32::from(swizzle[3]);
    (bank as u32) << 30 | u32::from(index) << 22 | sw << 14
}

#[cfg(test)]
mod tests {
    use super::*;

    const XYZW: u8 = 0xf;

    fn mov_o0() -> [u32; 4] {
        encode(Op::Mov, (Bank::Output, 0, XYZW), false, 0, &[src(Bank::Input, 0)])
    }

    fn words(code: &[[u32; 4]]) -> Vec<u32> {
        code.iter().flatten().copied().collect()
    }

    #[test]
    fn validation_rejects_bad_programs() {
        assert!(decode(0, &words(&[mov_o0()])).is_ok());
        assert!(decode(1, &words(&[mov_o0()])).is_ok());
        // o0 only partly written
        let partial = encode(Op::Mov, (Bank::Output, 0, 7), false, 0, &[src(Bank::Input, 0)]);
        assert!(decode(0, &words(&[partial])).is_err());
        // reserved bit in W0 and in a source
        let mut bad = mov_o0();
        bad[0] |= 1;
        assert!(decode(0, &words(&[bad])).is_err());
        let mut bad = mov_o0();
        bad[1] |= 1;
        assert!(decode(0, &words(&[bad])).is_err());
        // an unused source must be zero
        let mut bad = mov_o0();
        bad[2] = src(Bank::Temp, 0);
        assert!(decode(0, &words(&[bad])).is_err());
        // TEX and KIL are FS-only; the sampler must exist
        let tex = encode(Op::Tex, (Bank::Output, 0, XYZW), false, 3, &[src(Bank::Input, 1)]);
        assert!(decode(1, &words(&[tex])).is_ok());
        assert!(decode(0, &words(&[tex])).is_err());
        let tex4 = encode(Op::Tex, (Bank::Output, 0, XYZW), false, 4, &[src(Bank::Input, 1)]);
        assert!(decode(1, &words(&[tex4])).is_err());
        // outputs cannot be read; inputs cannot be written
        let read_o = encode(Op::Mov, (Bank::Output, 0, XYZW), false, 0, &[src(Bank::Output, 0)]);
        assert!(decode(0, &words(&[read_o])).is_err());
        let write_v = encode(Op::Mov, (Bank::Input, 0, XYZW), false, 0, &[src(Bank::Input, 0)]);
        assert!(decode(0, &words(&[write_v, mov_o0()])).is_err());
        // FS has v0..v8 and o0..o1; VS has v0..v15 and o0..o8
        let v9 = encode(Op::Mov, (Bank::Output, 0, XYZW), false, 0, &[src(Bank::Input, 9)]);
        assert!(decode(0, &words(&[v9])).is_ok());
        assert!(decode(1, &words(&[v9])).is_err());
        let o2 = encode(Op::Mov, (Bank::Output, 2, XYZW), false, 0, &[src(Bank::Input, 0)]);
        assert!(decode(0, &words(&[mov_o0(), o2])).is_ok());
        assert!(decode(1, &words(&[mov_o0(), o2])).is_err());
        // limits: 128 VS / 64 FS instructions, 8 texture fetches
        let nop = encode(Op::Nop, (Bank::Input, 0, 0), false, 0, &[]);
        let mut long = vec![nop; 127];
        long.push(mov_o0());
        assert!(decode(0, &words(&long)).is_ok());
        long.insert(0, nop);
        assert!(decode(0, &words(&long)).is_err());
        assert!(decode(1, &words(&[[nop; 63].as_slice(), &[mov_o0()]].concat())).is_ok());
        assert!(decode(1, &words(&[[nop; 64].as_slice(), &[mov_o0()]].concat())).is_err());
        let mut many_tex = vec![tex; 9];
        assert!(decode(1, &words(&many_tex)).is_err());
        many_tex.pop();
        assert!(decode(1, &words(&many_tex)).is_ok());
        // END only last; FP16 only for the FS
        let end = encode(Op::End, (Bank::Input, 0, 0), false, 0, &[]);
        assert!(decode(0, &words(&[mov_o0(), end])).is_ok());
        assert!(decode(0, &words(&[end, mov_o0()])).is_err());
        assert!(decode(0x11, &words(&[mov_o0()])).is_ok());
        assert!(decode(0x10, &words(&[mov_o0()])).is_ok()); // VS FP16 (v2.1)
        assert!(decode(0x20, &words(&[mov_o0()])).is_err()); // unknown precision
    }

    fn run_vs(code: &[[u32; 4]], input: [f32; 4], consts: &[[f32; 4]; CONSTANTS]) -> [f32; 4] {
        let program = decode(0, &words(code)).unwrap();
        let mut m = Machine::new(&program, consts);
        for c in 0..4 {
            m.inputs[0][c] = [input[c]; LANES];
        }
        m.run(None);
        std::array::from_fn(|c| m.outputs[0][c][0])
    }

    #[test]
    fn swizzle_negate_abs_mask_and_saturate() {
        let consts = [[0.0; 4]; CONSTANTS];
        let neg_abs = src_swizzle(Bank::Input, 0, [3, 2, 1, 0]) | 1 << 13 | 1 << 12;
        let out = run_vs(
            &[encode(Op::Mov, (Bank::Output, 0, XYZW), false, 0, &[neg_abs])],
            [1.0, -2.0, 3.0, -4.0],
            &consts,
        );
        assert_eq!(out, [-4.0, -3.0, -2.0, -1.0]);
        let code = [
            encode(Op::Mov, (Bank::Output, 0, XYZW), true, 0, &[src(Bank::Input, 0)]),
            encode(Op::Mov, (Bank::Output, 0, 0b0100), false, 0, &[src(Bank::Const, 7)]),
        ];
        let mut consts = [[0.0; 4]; CONSTANTS];
        consts[7] = [9.0, 9.0, 5.5, 9.0];
        assert_eq!(run_vs(&code, [-1.0, 0.25, f32::NAN, 7.0], &consts), [0.0, 0.25, 5.5, 1.0]);
    }

    #[test]
    fn arithmetic_and_dot_products() {
        let mut consts = [[0.0; 4]; CONSTANTS];
        consts[0] = [1.0, 2.0, 3.0, 4.0];
        let c0 = src(Bank::Const, 0);
        let v0 = src(Bank::Input, 0);
        let o = (Bank::Output, 0, XYZW);
        assert_eq!(run_vs(&[encode(Op::Dp4, o, false, 0, &[v0, c0])], [1.0, 1.0, 1.0, 1.0], &consts), [10.0; 4]);
        assert_eq!(run_vs(&[encode(Op::Dp3, o, false, 0, &[v0, c0])], [1.0, 1.0, 1.0, 1.0], &consts), [6.0; 4]);
        assert_eq!(
            run_vs(&[encode(Op::Mad, o, false, 0, &[v0, c0, c0])], [2.0, 2.0, 2.0, 2.0], &consts),
            [3.0, 6.0, 9.0, 12.0]
        );
        assert_eq!(
            run_vs(&[encode(Op::Slt, o, false, 0, &[v0, c0])], [0.0, 2.0, f32::NAN, 5.0], &consts),
            [1.0, 0.0, 0.0, 0.0]
        );
        assert_eq!(
            run_vs(&[encode(Op::Sge, o, false, 0, &[v0, c0])], [0.0, 2.0, f32::NAN, 5.0], &consts),
            [0.0, 1.0, 0.0, 1.0]
        );
        assert_eq!(
            run_vs(&[encode(Op::Cmp, o, false, 0, &[v0, c0, src(Bank::Const, 1)])], [-1.0, 0.0, -0.0, f32::NAN], &consts),
            [1.0, 0.0, 0.0, 0.0]
        );
        assert_eq!(
            run_vs(&[encode(Op::Frc, o, false, 0, &[v0])], [1.25, -1.25, 3.0, -0.5], &consts),
            [0.25, 0.75, 0.0, 0.5]
        );
        assert_eq!(run_vs(&[encode(Op::Rcp, o, false, 0, &[v0])], [4.0, 9.0, 9.0, 9.0], &consts), [0.25; 4]);
        assert_eq!(run_vs(&[encode(Op::Rsq, o, false, 0, &[v0])], [16.0, 9.0, 9.0, 9.0], &consts), [0.25; 4]);
        assert_eq!(run_vs(&[encode(Op::Ex2, o, false, 0, &[v0])], [-2.0, 9.0, 9.0, 9.0], &consts), [0.25; 4]);
        assert_eq!(run_vs(&[encode(Op::Lg2, o, false, 0, &[v0])], [0.25, 9.0, 9.0, 9.0], &consts), [-2.0; 4]);
        // Results and inputs flush denormals.
        let out = run_vs(&[encode(Op::Mul, o, false, 0, &[v0, v0])], [1.0e-20, -1.0e-20, 1.0e-30, 2.0], &consts);
        assert_eq!(out.map(f32::to_bits), [0, 0, 0, 4.0f32.to_bits()]);
    }

    #[test]
    fn fp16_rounds_inputs_constants_and_results() {
        let mut consts = [[0.0; 4]; CONSTANTS];
        consts[0] = [1.0 + 1.0 / 4096.0, 70000.0, 0.0, 0.0];
        let code = [encode(Op::Mov, (Bank::Output, 0, XYZW), false, 0, &[src(Bank::Const, 0)])];
        let program = decode(0x11, &words(&code)).unwrap();
        let mut m = Machine::new(&program, &consts);
        m.run(None);
        assert_eq!(m.outputs[0][0][0], 1.0);
        assert_eq!(m.outputs[0][1][0], f32::INFINITY);
    }

    /// `tools/vpu/fixtures/sample.hex` is assembled by `vpuasm.py`; the Python
    /// tests check it is current, this checks the VPU decodes it the same way.
    #[test]
    fn decodes_the_assembler_fixture() {
        let hex = include_str!("../../../tools/vpu/fixtures/sample.hex");
        let w: Vec<u32> = hex.split_whitespace().map(|x| u32::from_str_radix(x, 16).unwrap()).collect();
        assert_eq!(w[1] as usize * 4, w.len() - 2);
        let p = decode(w[0], &w[2..]).unwrap();
        assert_eq!((p.stage, p.precision), (Stage::Fragment, Precision::Fp16));
        assert!(p.kills && p.writes_depth);
        assert_eq!(p.samplers_used, 1 << 3);
        let mad = encode(
            Op::Mad,
            (Bank::Temp, 1, 0b0101),
            true,
            0,
            &[
                src_swizzle(Bank::Input, 1, [1, 2, 0, 3]) | 1 << 13,
                src(Bank::Const, 4) | 1 << 12,
                src(Bank::Temp, 0),
            ],
        );
        assert_eq!(&w[2..6], &mad);
        assert_eq!(p.code[1].op, Op::Txb);
        assert_eq!(p.code[1].src[0].swizzle, [0; 4]);
        assert_eq!(p.code[4].src[0].index, 255);
    }

    #[test]
    fn h_flag_rounds_sources_and_results() {
        let mut consts = [[0.0; 4]; CONSTANTS];
        consts[0] = [1.0 + 1.0 / 2048.0, 0.0, 0.0, 0.0]; // tie: rounds to 1.0
        let o = (Bank::Output, 0, XYZW);
        let plain = encode(Op::Mov, o, false, 0, &[src(Bank::Const, 0)]);
        let half = encode_h(Op::Mov, o, false, 0, true, &[src(Bank::Const, 0)]);
        let run = |code: [u32; 4]| {
            let program = decode(0, &words(&[code])).unwrap();
            let mut m = Machine::new(&program, &consts);
            m.run(None);
            m.outputs[0][0][0]
        };
        assert_eq!(run(plain), 1.0 + 1.0 / 2048.0);
        assert_eq!(run(half), 1.0);
        // The H flag also works in the VS with a program-wide FP16 stage word.
        let program = decode(0x10, &words(&[plain])).unwrap();
        let mut m = Machine::new(&program, &consts);
        m.run(None);
        assert_eq!(m.outputs[0][0][0], 1.0);
        // Packed and colour-8 opcodes reject H.
        let bad = encode_h(Op::Pmov, o, false, 0, true, &[src(Bank::Input, 0)]);
        assert!(decode(1, &words(&[bad])).is_err());
    }

    #[test]
    fn colour8_ops_pack_multiply_and_unpack() {
        let mut consts = [[0.0; 4]; CONSTANTS];
        consts[0] = [f32::from_bits(0x8080_8080); 4];
        let code = [
            encode(Op::Pk8, (Bank::Temp, 0, XYZW), false, 0, &[src(Bank::Input, 1)]),
            encode(Op::Mul8, (Bank::Temp, 1, XYZW), false, 0, &[src(Bank::Temp, 0), src(Bank::Const, 0)]),
            encode(Op::Up8, (Bank::Output, 0, XYZW), false, 0, &[src(Bank::Temp, 1)]),
        ];
        let program = decode(1, &words(&code)).unwrap();
        let mut m = Machine::new(&program, &consts);
        for c in 0..4 {
            m.inputs[1][c][0] = [1.0, 0.5, 0.0, 1.0][c];
        }
        m.run(None);
        // 255*128 -> 128, 128*128 -> 64, 0, 255*128 -> 128
        assert_eq!(m.outputs[0][0][0], 128.0 / 255.0);
        assert_eq!(m.outputs[0][1][0], 64.0 / 255.0);
        assert_eq!(m.outputs[0][2][0], 0.0);
        assert_eq!(m.outputs[0][3][0], 128.0 / 255.0);

        // Every 8-bit value survives UP8 -> output conversion.
        let code = [encode(Op::Up8, (Bank::Output, 0, XYZW), false, 0, &[src(Bank::Input, 0)])];
        let program = decode(1, &words(&code)).unwrap();
        let mut m = Machine::new(&program, &[[0.0; 4]; CONSTANTS]);
        for v in 0..=255u32 {
            m.inputs[0][0][0] = f32::from_bits(v << 24 | v << 16 | v << 8 | v);
            m.run(None);
            for c in 0..4 {
                assert_eq!(fmath::unorm8(m.outputs[0][c][0]), v);
            }
        }
        // SPA8 copies the alpha byte.
        let code = [
            encode(Op::Pk8, (Bank::Temp, 0, XYZW), false, 0, &[src(Bank::Input, 1)]),
            encode(Op::Spa8, (Bank::Temp, 1, XYZW), false, 0, &[src(Bank::Temp, 0)]),
            encode(Op::Up8, (Bank::Output, 0, XYZW), false, 0, &[src(Bank::Temp, 1)]),
        ];
        let program = decode(1, &words(&code)).unwrap();
        let mut m = Machine::new(&program, &[[0.0; 4]; CONSTANTS]);
        for c in 0..4 {
            m.inputs[1][c][0] = [1.0, 0.5, 0.25, 0.75][c];
        }
        m.run(None);
        for c in 0..4 {
            assert_eq!(fmath::unorm8(m.outputs[0][c][0]), 0xbf);
        }
    }

    #[test]
    fn packed_half_round_trips_and_arithmetic() {
        let code = [
            encode(Op::Pkh, (Bank::Temp, 0, XYZW), false, 0, &[src(Bank::Input, 0), src(Bank::Input, 1)]),
            encode(Op::Padd, (Bank::Temp, 1, XYZW), false, 0, &[src(Bank::Temp, 0), src(Bank::Temp, 0)]),
            encode(Op::Uph0, (Bank::Output, 0, XYZW), false, 0, &[src(Bank::Temp, 1)]),
        ];
        let program = decode(0, &words(&code)).unwrap();
        let mut m = Machine::new(&program, &[[0.0; 4]; CONSTANTS]);
        for c in 0..4 {
            m.inputs[0][c][0] = [1.0, 2.0, 3.0, 4.0][c];
            m.inputs[1][c][0] = [5.0, 6.0, 7.0, 8.0][c];
        }
        m.run(None);
        assert_eq!([0, 1, 2, 3].map(|c| m.outputs[0][c][0]), [2.0, 4.0, 6.0, 8.0]);

        // PMUL, PMIN/PMAX, PCMP, PSLT and the DAZ16 read.
        let code = [
            encode(Op::Pmul, (Bank::Temp, 0, XYZW), false, 0, &[src(Bank::Input, 0), src(Bank::Input, 1)]),
            encode(Op::Uph0, (Bank::Output, 0, XYZW), false, 0, &[src(Bank::Temp, 0)]),
        ];
        let program = decode(0, &words(&code)).unwrap();
        let mut m = Machine::new(&program, &[[0.0; 4]; CONSTANTS]);
        let pair = |hi: u16, lo: u16| f32::from_bits((hi as u32) << 16 | lo as u32);
        m.inputs[0][0][0] = pair(0x3e00, 0x4000); // 1.5, 2
        m.inputs[0][1][0] = pair(0x0000, 0x3c00); // 0, 1
        m.inputs[1][0][0] = pair(0x4000, 0x4200); // 2, 3
        m.inputs[1][1][0] = pair(0x4500, 0x3c00); // 5, 1
        m.run(None);
        assert_eq!([0, 1, 2, 3].map(|c| m.outputs[0][c][0]), [3.0, 6.0, 0.0, 1.0]);

        // 0x0001 is a binary16 subnormal: DAZ16 reads it as zero.
        let half_bits = |hi: u16, lo: u16| f32::from_bits((hi as u32) << 16 | lo as u32);
        let code = [
            encode(Op::Padd, (Bank::Temp, 0, XYZW), false, 0, &[src(Bank::Input, 0), src(Bank::Input, 1)]),
            encode(Op::Uph0, (Bank::Output, 0, XYZW), false, 0, &[src(Bank::Temp, 0)]),
        ];
        let program = decode(0, &words(&code)).unwrap();
        let mut m = Machine::new(&program, &[[0.0; 4]; CONSTANTS]);
        for c in 0..4 {
            m.inputs[0][c][0] = half_bits(0x0001, 0x3c00);
            m.inputs[1][c][0] = half_bits(0x0001, 0x3c00);
        }
        m.run(None);
        assert_eq!([0, 1, 2, 3].map(|c| m.outputs[0][c][0]), [0.0, 2.0, 0.0, 2.0]);
    }

    fn ctrl(op: Op, cond: Cond, src: &[u32]) -> [u32; 4] {
        encode_control(op, cond, 0, src)
    }

    /// `v0.x` iterations (max 8) of `r0 += c1`, skipping or leaving by `v0.y`.
    #[test]
    fn vsi2_branches_and_loops_per_lane() {
        let mut consts = [[0.0; 4]; CONSTANTS];
        consts[1] = [1.0; 4];
        for k in 0..8 {
            consts[8 + k] = [(1 << k) as f32; 4];
        }
        let temp = |i| (Bank::Temp, i, XYZW);
        let (r0, r1, c1) = (src(Bank::Temp, 0), src(Bank::Temp, 1), src(Bank::Const, 1));
        let v0x = src_swizzle(Bank::Input, 0, [0; 4]);
        let v0y = src_swizzle(Bank::Input, 0, [1; 4]);
        let code = [
            encode_control(Op::Loop, Cond::Always, 8, &[v0x]),
            // if i == v0.y: i += 1, continue
            ctrl(Op::If, Cond::Eq, &[r1, v0y]),
            encode(Op::Add, temp(1), false, 0, &[r1, c1]),
            ctrl(Op::Cont, Cond::Always, &[]),
            ctrl(Op::Endif, Cond::Always, &[]),
            encode(Op::Ldc, temp(2), false, 0, &[src(Bank::Const, 8), r1]),
            encode(Op::Add, temp(0), false, 0, &[r0, src(Bank::Temp, 2)]),
            encode(Op::Add, temp(1), false, 0, &[r1, c1]),
            ctrl(Op::Endloop, Cond::Always, &[]),
            encode(Op::Mov, (Bank::Output, 0, XYZW), false, 0, &[r0]),
        ];
        let program = decode(0x100, &words(&code)).unwrap();
        let mut m = Machine::new(&program, &consts);
        m.inputs[0][0] = [0.0, 3.0, 100.0, f32::NAN]; // iteration counts
        m.inputs[0][1] = [9.0, 1.0, 9.0, 9.0]; // skipped index
        m.run(None);
        assert_eq!(m.outputs[0][0], [0.0, 5.0, 255.0, 0.0]);

        // IF/ELSE and a conditional BRK.
        let code = [
            ctrl(Op::Loop, Cond::Always, &[]),
            ctrl(Op::Endloop, Cond::Always, &[]),
        ];
        assert!(decode(0x100, &words(&code)).is_err()); // max 0 and no o0
        let code = [
            encode_control(Op::Loop, Cond::Always, 10, &[]),
            ctrl(Op::Brk, Cond::Ge, &[r0, v0x]),
            encode(Op::Add, temp(0), false, 0, &[r0, c1]),
            ctrl(Op::Endloop, Cond::Always, &[]),
            ctrl(Op::If, Cond::Lt, &[r0, v0y]),
            encode(Op::Mov, (Bank::Output, 0, XYZW), false, 0, &[r0]),
            ctrl(Op::Else, Cond::Always, &[]),
            encode(Op::Mov, (Bank::Output, 0, XYZW), false, 0, &[c1]),
            ctrl(Op::Endif, Cond::Always, &[]),
        ];
        let program = decode(0x100, &words(&code)).unwrap();
        let mut m = Machine::new(&program, &consts);
        m.inputs[0][0] = [2.0, 7.0, 20.0, f32::NAN];
        m.inputs[0][1] = [5.0, 5.0, 50.0, 50.0];
        m.run(None);
        assert_eq!(m.outputs[0][0], [2.0, 1.0, 10.0, 10.0]);
    }

    #[test]
    fn executed_counts_follow_each_lane() {
        let (c0, c1, v0x) = (src(Bank::Const, 0), src(Bank::Const, 1), src_swizzle(Bank::Input, 0, [0; 4]));
        let r0 = src(Bank::Temp, 0);
        let code = [
            encode(Op::Mov, (Bank::Temp, 0, XYZW), false, 0, &[c0]),
            encode_control(Op::Loop, Cond::Always, 8, &[]),
            ctrl(Op::Brk, Cond::Ge, &[r0, v0x]),
            encode(Op::Add, (Bank::Temp, 0, XYZW), false, 0, &[r0, c1]),
            ctrl(Op::Endloop, Cond::Always, &[]),
            mov_o0(),
        ];
        let program = decode(0x101, &words(&code)).unwrap();
        let mut consts = [[0.0; 4]; CONSTANTS];
        consts[1] = [1.0; 4];
        let mut machine = Machine::new(&program, &consts);
        machine.inputs[0][0] = [0.0, 1.0, 3.0, 100.0];
        machine.run(None);
        // mov, loop, k * (brk, add, endloop), the breaking brk, mov o0.
        assert_eq!(machine.executed, [4, 7, 13, 27]);
    }

    #[test]
    fn vsi2_validation() {
        let o0 = mov_o0();
        let c = src(Bank::Const, 0);
        let if_ = ctrl(Op::If, Cond::Lt, &[c, c]);
        let endif = ctrl(Op::Endif, Cond::Always, &[]);
        let else_ = ctrl(Op::Else, Cond::Always, &[]);
        let looped = |max| encode_control(Op::Loop, Cond::Always, max, &[]);
        let endloop = ctrl(Op::Endloop, Cond::Always, &[]);
        let brk = ctrl(Op::Brk, Cond::Always, &[]);
        let ok = |code: &[[u32; 4]]| decode(0x101, &words(code)).is_ok();
        assert!(ok(&[if_, else_, endif, o0]));
        assert!(decode(1, &words(&[if_, endif, o0])).is_err()); // VSIv1
        assert!(decode(0x201, &words(&[o0])).is_err()); // unknown ISA
        assert!(!ok(&[if_, o0]));
        assert!(!ok(&[endif, o0]));
        assert!(!ok(&[if_, else_, else_, endif, o0]));
        assert!(!ok(&[looped(2), endif, o0]));
        assert!(!ok(&[brk, o0]));
        assert!(!ok(&[ctrl(Op::If, Cond::Always, &[c, c]), endif, o0]));
        assert!(!ok(&[looped(0), endloop, o0]));
        let nest = |open: [u32; 4], close: [u32; 4], n: usize| {
            [vec![open; n], vec![close; n], vec![o0]].concat()
        };
        assert!(ok(&nest(if_, endif, 8)) && !ok(&nest(if_, endif, 9)));
        assert!(ok(&nest(looped(1), endloop, 4)) && !ok(&nest(looped(1), endloop, 5)));
        // Executed: 1 + 255 * 4 + 2 = 1023, so one more NOP reaches the FS limit.
        let nop = encode(Op::Nop, (Bank::Input, 0, 0), false, 0, &[]);
        let body = |extra: usize| {
            let mut v = vec![looped(255), nop, nop, nop, endloop, o0, o0];
            v.extend(vec![nop; extra]);
            v
        };
        assert!(ok(&body(1)) && !ok(&body(2)));
        assert_eq!(decode(0x101, &words(&body(1))).unwrap().cost, 1024);
        let tex = encode(Op::Tex, (Bank::Temp, 0, XYZW), false, 0, &[src(Bank::Input, 1)]);
        assert!(ok(&[looped(32), tex, endloop, o0]));
        assert!(!ok(&[looped(33), tex, endloop, o0]));
        // LDC reads its table from the constant bank only.
        let ldc = |s| encode(Op::Ldc, (Bank::Temp, 0, XYZW), false, 0, &[s, c]);
        assert!(ok(&[ldc(c), o0]));
        assert!(!ok(&[ldc(src(Bank::Temp, 1)), o0]));
    }

    /// `tools/vpu/fixtures/loop.fsh` as assembled by `vpuasm.py`.
    #[test]
    fn decodes_the_vsi2_fixture() {
        let hex = include_str!("../../../tools/vpu/fixtures/loop.hex");
        let w: Vec<u32> = hex.split_whitespace().map(|x| u32::from_str_radix(x, 16).unwrap()).collect();
        let p = decode(w[0], &w[2..]).unwrap();
        assert_eq!((p.isa, p.stage), (2, Stage::Fragment));
        let mut consts = [[0.0; 4]; CONSTANTS];
        consts[1] = [0.0, 1.0, 0.0, 0.0];
        consts[2] = [3.0; 4];
        for k in 0..3 {
            consts[16 + k] = [1.0, 0.0, 0.0, 0.0];
            consts[24 + k] = [0.125; 4];
        }
        let mut m = Machine::new(&p, &consts);
        m.inputs[1][0] = [1.0, -1.0, 1.0, -1.0];
        m.run(None);
        assert_eq!(m.outputs[0][0], [0.375, 0.0, 0.375, 0.0]);
    }

    #[test]
    fn kil_marks_lanes() {
        let code = [
            encode(Op::Kil, (Bank::Input, 0, 0), false, 0, &[src(Bank::Input, 1)]),
            mov_o0(),
        ];
        let program = decode(1, &words(&code)).unwrap();
        assert!(program.kills);
        let consts = [[0.0; 4]; CONSTANTS];
        let mut m = Machine::new(&program, &consts);
        m.inputs[1][2] = [0.0, -1.0, 1.0, -0.0];
        m.run(None);
        assert_eq!(m.killed, [false, true, false, false]);
    }
}
