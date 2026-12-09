//! Extension F: binary32 operations on the general-purpose registers
//! (doc/spec_CPU.md section 4.7). Shared by every CPU engine.
//!
//! Host `f32` arithmetic is IEEE 754 with round-to-nearest-even and subnormal
//! support, which is the only environment Extension F defines. NaN payloads
//! differ between hosts, so every NaN result is replaced by [`CANONICAL_NAN`].

/// Primary opcode of the EXTR format that carries Extension F.
pub const EXTR_OPCODE: u32 = 0x39;
pub(crate) const EXTR_OPCODE_U8: u8 = EXTR_OPCODE as u8;
pub const CANONICAL_NAN: u32 = 0x7FC0_0000;
const SIGN: u32 = 0x8000_0000;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum FpuOp {
    Add,
    Sub,
    Mul,
    Div,
    Abs,
    Neg,
    Sqrt,
    ToSigned,
    FromSigned,
    ToUnsigned,
    FromUnsigned,
    Eq,
    Lt,
    Le,
    Mad,
    Max,
    Min,
}

/// `op2` order.
const OPS: [FpuOp; 17] = [
    FpuOp::Add,
    FpuOp::Sub,
    FpuOp::Mul,
    FpuOp::Div,
    FpuOp::Abs,
    FpuOp::Neg,
    FpuOp::Sqrt,
    FpuOp::ToSigned,
    FpuOp::FromSigned,
    FpuOp::ToUnsigned,
    FpuOp::FromUnsigned,
    FpuOp::Eq,
    FpuOp::Lt,
    FpuOp::Le,
    FpuOp::Mad,
    FpuOp::Max,
    FpuOp::Min,
];

impl FpuOp {
    /// Number of source registers: `rs1`, `rs2`, `rs3` in that order.
    pub fn sources(self) -> u8 {
        use FpuOp::*;
        match self {
            Abs | Neg | Sqrt | ToSigned | FromSigned | ToUnsigned | FromUnsigned => 1,
            Add | Sub | Mul | Div | Eq | Lt | Le | Max | Min => 2,
            Mad => 3,
        }
    }

    pub fn mnemonic(self) -> &'static str {
        use FpuOp::*;
        match self {
            Add => "FADD",
            Sub => "FSUB",
            Mul => "FMUL",
            Div => "FDIV",
            Abs => "FABS",
            Neg => "FNEG",
            Sqrt => "FSQRT",
            ToSigned => "FFTS",
            FromSigned => "FSTF",
            ToUnsigned => "FFTU",
            FromUnsigned => "FUTF",
            Eq => "FEQ",
            Lt => "FLT",
            Le => "FLE",
            Mad => "FMAD",
            Max => "FMAX",
            Min => "FMIN",
        }
    }

    /// Cycles from issue to commit on the Cached, JIT and Pipeline CPUs.
    pub fn latency(self) -> u32 {
        use FpuOp::*;
        match self {
            Add | Sub | Mul | Mad | ToSigned | FromSigned | ToUnsigned | FromUnsigned => 3,
            Div | Sqrt => 16,
            Abs | Neg | Eq | Lt | Le | Max | Min => 1,
        }
    }
}

/// A decoded Extension F instruction. Unused source fields are R0.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct FpuInstruction {
    pub op: FpuOp,
    pub rd: u8,
    pub rs1: u8,
    pub rs2: u8,
    pub rs3: u8,
}

impl FpuInstruction {
    /// Decode `[0x39][op2:6][rd:5][rs1:5][rs2:5][rs3:5]`. `None` is an illegal
    /// instruction: an undefined `op2` or a nonzero unused register field.
    pub fn decode(raw: u32) -> Option<Self> {
        if raw >> 26 != EXTR_OPCODE {
            return None;
        }
        let op = *OPS.get(((raw >> 20) & 0x3F) as usize)?;
        let field = |shift: u32| ((raw >> shift) & 0x1F) as u8;
        let insn = Self {
            op,
            rd: field(15),
            rs1: field(10),
            rs2: field(5),
            rs3: field(0),
        };
        let sources = op.sources();
        ((sources >= 2 || insn.rs2 == 0) && (sources >= 3 || insn.rs3 == 0)).then_some(insn)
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
        match op.sources() {
            1 => format!("{name} R{rd}, R{rs1}"),
            2 => format!("{name} R{rd}, R{rs1}, R{rs2}"),
            _ => format!("{name} R{rd}, R{rs1}, R{rs2}, R{rs3}"),
        }
    }
}

fn is_nan(bits: u32) -> bool {
    bits & !SIGN > 0x7F80_0000
}

fn canonical(value: f32) -> u32 {
    if value.is_nan() {
        CANONICAL_NAN
    } else {
        value.to_bits()
    }
}

/// IEEE 754-2008 `minNum`/`maxNum` with `-0.0 < +0.0`.
fn min_max(a: u32, b: u32, max: bool) -> u32 {
    match (is_nan(a), is_nan(b)) {
        (true, true) => CANONICAL_NAN,
        (true, false) => b,
        (false, true) => a,
        (false, false) => {
            let (x, y) = (f32::from_bits(a), f32::from_bits(b));
            if x == y {
                // Equal values differ in bits only for the two zeros.
                if max { a & b } else { a | b }
            } else if (x > y) == max {
                a
            } else {
                b
            }
        }
    }
}

/// Result of one instruction from the register values of `rs1..rs3`.
pub fn execute(op: FpuOp, a: u32, b: u32, c: u32) -> u32 {
    use FpuOp::*;
    let (x, y) = (f32::from_bits(a), f32::from_bits(b));
    match op {
        Add => canonical(x + y),
        Sub => canonical(x - y),
        Mul => canonical(x * y),
        Div => canonical(x / y),
        Abs => a & !SIGN,
        Neg => a ^ SIGN,
        Sqrt => canonical(x.sqrt()),
        // Rust casts truncate and saturate but turn NaN into 0.
        ToSigned if x.is_nan() => i32::MAX as u32,
        ToSigned => x as i32 as u32,
        FromSigned => (a as i32 as f32).to_bits(),
        ToUnsigned if x.is_nan() => u32::MAX,
        ToUnsigned => x as u32,
        FromUnsigned => (a as f32).to_bits(),
        Eq => u32::from(x == y),
        Lt => u32::from(x < y),
        Le => u32::from(x <= y),
        Mad => canonical(x.mul_add(y, f32::from_bits(c))),
        Max => min_max(a, b, true),
        Min => min_max(a, b, false),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use FpuOp::*;

    const INF: u32 = 0x7F80_0000;
    const NINF: u32 = 0xFF80_0000;
    const NZERO: u32 = 0x8000_0000;
    const PAYLOAD_NAN: u32 = 0xFFC1_2345;

    fn f(value: f32) -> u32 {
        value.to_bits()
    }

    #[test]
    fn arithmetic_returns_canonical_nan_and_keeps_subnormals() {
        assert_eq!(execute(Add, f(1.5), f(2.25), 0), f(3.75));
        assert_eq!(execute(Sub, f(1.0), f(2.0), 0), f(-1.0));
        assert_eq!(execute(Div, f(1.0), NZERO, 0), NINF);
        assert_eq!(execute(Sqrt, NZERO, 0, 0), NZERO);
        for (op, a, b) in [
            (Add, INF, NINF),
            (Sub, PAYLOAD_NAN, f(1.0)),
            (Mul, 0, INF),
            (Div, 0, 0),
            (Sqrt, f(-1.0), 0),
        ] {
            assert_eq!(execute(op, a, b, 0), CANONICAL_NAN, "{op:?}");
        }
        assert_eq!(execute(Mad, 0, INF, f(1.0)), CANONICAL_NAN);
        // The smallest subnormal doubles instead of being flushed.
        assert_eq!(execute(Add, 1, 1, 0), 2);
        assert_eq!(execute(Mul, 0x0080_0000, f(0.5), 0), 0x0040_0000);
        // Ties go to even.
        assert_eq!(execute(Add, f(16_777_216.0), f(1.0), 0), f(16_777_216.0));
        assert_eq!(execute(Add, f(16_777_218.0), f(1.0), 0), f(16_777_220.0));
    }

    #[test]
    fn sign_operations_change_only_the_sign_bit() {
        assert_eq!(execute(Abs, PAYLOAD_NAN, 0, 0), PAYLOAD_NAN & !SIGN);
        assert_eq!(execute(Neg, PAYLOAD_NAN, 0, 0), PAYLOAD_NAN ^ SIGN);
        assert_eq!(execute(Neg, 0, 0, 0), NZERO);
    }

    #[test]
    fn multiply_add_rounds_once() {
        // (1 + 2^-12)^2 - (1 + 2^-11) = 2^-24, which a rounded product loses.
        let a = f(1.0 + 1.0 / 4096.0);
        let c = f(-(1.0 + 1.0 / 2048.0));
        assert_eq!(execute(Mad, a, a, c), 0x3380_0000);
        assert_eq!(execute(Add, execute(Mul, a, a, 0), c, 0), 0);
    }

    #[test]
    fn integer_conversions_saturate() {
        for (value, signed, unsigned) in [
            (f(2.9), 2, 2),
            (f(-2.9), -2i32 as u32, 0),
            (f(-0.5), 0, 0),
            (f(2_147_483_648.0), i32::MAX as u32, 0x8000_0000),
            (f(-3.0e9), i32::MIN as u32, 0),
            (f(5.0e9), i32::MAX as u32, u32::MAX),
            (INF, i32::MAX as u32, u32::MAX),
            (NINF, i32::MIN as u32, 0),
            (PAYLOAD_NAN, i32::MAX as u32, u32::MAX),
        ] {
            assert_eq!(execute(ToSigned, value, 0, 0), signed, "{value:08X}");
            assert_eq!(execute(ToUnsigned, value, 0, 0), unsigned, "{value:08X}");
        }
        assert_eq!(execute(FromSigned, u32::MAX, 0, 0), f(-1.0));
        assert_eq!(execute(FromUnsigned, u32::MAX, 0, 0), f(4_294_967_296.0));
        assert_eq!(execute(FromSigned, 16_777_217, 0, 0), f(16_777_216.0));
        assert_eq!(execute(FromSigned, 16_777_219, 0, 0), f(16_777_220.0));
    }

    #[test]
    fn comparisons_are_false_for_nan_and_equate_zeros() {
        assert_eq!(execute(Eq, 0, NZERO, 0), 1);
        assert_eq!(execute(Lt, NZERO, 0, 0), 0);
        assert_eq!(execute(Le, 0, NZERO, 0), 1);
        assert_eq!(execute(Lt, f(-2.0), f(1.0), 0), 1);
        for op in [Eq, Lt, Le] {
            assert_eq!(execute(op, PAYLOAD_NAN, PAYLOAD_NAN, 0), 0);
            assert_eq!(execute(op, f(1.0), PAYLOAD_NAN, 0), 0);
        }
    }

    #[test]
    fn min_max_prefer_numbers_and_order_zeros() {
        assert_eq!(execute(Max, f(1.0), f(-2.0), 0), f(1.0));
        assert_eq!(execute(Min, f(1.0), f(-2.0), 0), f(-2.0));
        for (a, b) in [(0, NZERO), (NZERO, 0)] {
            assert_eq!(execute(Max, a, b, 0), 0);
            assert_eq!(execute(Min, a, b, 0), NZERO);
        }
        for op in [Max, Min] {
            assert_eq!(execute(op, PAYLOAD_NAN, f(3.0), 0), f(3.0));
            assert_eq!(execute(op, f(3.0), PAYLOAD_NAN, 0), f(3.0));
            assert_eq!(execute(op, PAYLOAD_NAN, PAYLOAD_NAN, 0), CANONICAL_NAN);
        }
    }

    #[test]
    fn decode_rejects_undefined_op2_and_unused_fields() {
        let word = |op2: u32, rs2: u32, rs3: u32| {
            (EXTR_OPCODE << 26) | (op2 << 20) | (1 << 15) | (2 << 10) | (rs2 << 5) | rs3
        };
        let add = FpuInstruction::decode(word(0x00, 3, 0)).unwrap();
        assert_eq!(add.format(), "FADD R1, R2, R3");
        let mad = FpuInstruction::decode(word(0x0E, 3, 4)).unwrap();
        assert_eq!(mad.format(), "FMAD R1, R2, R3, R4");
        assert_eq!(FpuInstruction::decode(word(0x10, 3, 0)).unwrap().op, Min);
        assert!(FpuInstruction::decode(word(0x11, 0, 0)).is_none());
        assert!(FpuInstruction::decode(word(0x00, 3, 4)).is_none());
        assert!(FpuInstruction::decode(word(0x06, 3, 0)).is_none());
        assert!(FpuInstruction::decode(word(0x06, 0, 4)).is_none());
    }
}
