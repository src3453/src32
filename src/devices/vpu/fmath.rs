//! VPU v2 arithmetic (doc/spec_VPU.md §11.4): binary32 with round-to-nearest-even,
//! denormals flushed on input and output (sign kept), and RCP/RSQ/EX2/LG2 by
//! table lookup plus linear interpolation. Every fixed-function step of the
//! pipeline and every shader instruction goes through these helpers so the
//! emulator and the FPGA agree bit for bit. Host FPU modes are not used.

use super::shader_tables::{EX2, LG2, RCP, RSQ_EVEN, RSQ_ODD};

const INDEX_SHIFT: u32 = 12;
const T_MASK: u32 = (1 << INDEX_SHIFT) - 1;

/// Flush a denormal to a zero of the same sign.
#[inline]
pub fn ftz(x: f32) -> f32 {
    if x.is_subnormal() { f32::from_bits(x.to_bits() & 0x8000_0000) } else { x }
}

#[inline]
pub fn add(a: f32, b: f32) -> f32 {
    ftz(ftz(a) + ftz(b))
}

#[inline]
pub fn sub(a: f32, b: f32) -> f32 {
    ftz(ftz(a) - ftz(b))
}

#[inline]
pub fn mul(a: f32, b: f32) -> f32 {
    ftz(ftz(a) * ftz(b))
}

/// `a * b + c`, rounded after the multiply (not fused).
#[inline]
pub fn mad(a: f32, b: f32, c: f32) -> f32 {
    add(mul(a, b), c)
}

/// `((a0*b0 + a1*b1) + a2*b2)`.
#[inline]
pub fn dot3(a: [f32; 3], b: [f32; 3]) -> f32 {
    add(add(mul(a[0], b[0]), mul(a[1], b[1])), mul(a[2], b[2]))
}

/// `(((a0*b0 + a1*b1) + a2*b2) + a3*b3)`.
#[inline]
pub fn dot4(a: [f32; 4], b: [f32; 4]) -> f32 {
    add(dot3([a[0], a[1], a[2]], [b[0], b[1], b[2]]), mul(a[3], b[3]))
}

/// `b < a` or `a` NaN picks `b`; otherwise `a` (so MIN(+0, -0) is +0).
#[inline]
pub fn min(a: f32, b: f32) -> f32 {
    let (a, b) = (ftz(a), ftz(b));
    if b < a || a.is_nan() { b } else { a }
}

#[inline]
pub fn max(a: f32, b: f32) -> f32 {
    let (a, b) = (ftz(a), ftz(b));
    if b > a || a.is_nan() { b } else { a }
}

/// Clamp to [0, 1]; NaN becomes 0.
#[inline]
pub fn saturate(x: f32) -> f32 {
    if x.is_nan() { 0.0 } else { x.clamp(0.0, 1.0) }
}

/// `floor`, converted to an integer: NaN is 0 and the result saturates.
#[inline]
pub fn floor_i32(x: f32) -> i32 {
    ftz(x).floor() as i32
}

fn parts(x: f32) -> (bool, i32, u32) {
    let bits = x.to_bits();
    (bits >> 31 != 0, ((bits >> 23) & 0xff) as i32 - 127, bits & 0x7f_ffff)
}

fn compose(negative: bool, exponent: i32, fraction: u32) -> f32 {
    if exponent < -126 {
        return if negative { -0.0 } else { 0.0 };
    }
    if exponent > 127 {
        return if negative { f32::NEG_INFINITY } else { f32::INFINITY };
    }
    f32::from_bits(u32::from(negative) << 31 | ((exponent + 127) as u32) << 23 | fraction)
}

/// Interpolate between `table[i]` and `table[i + 1]` by the 12-bit `t`
/// (truncating, the difference taken as `next - this`).
#[inline]
fn lerp(table: &[u32], fraction: u32) -> i64 {
    let i = (fraction >> INDEX_SHIFT) as usize;
    let t = i64::from(fraction & T_MASK);
    let a = i64::from(table[i]);
    let b = i64::from(table[i + 1]);
    a + (((b - a) * t) >> INDEX_SHIFT)
}

/// A table result in `[2^23, 2^24]` meaning `r / 2^24 * 2^e` as binary32.
fn from_unit(negative: bool, r: i64, e: i32) -> f32 {
    if r >= 1 << 24 {
        compose(negative, e, 0)
    } else {
        compose(negative, e - 1, (r - (1 << 23)) as u32)
    }
}

/// `1 / x`.
pub fn rcp(x: f32) -> f32 {
    let x = ftz(x);
    if x.is_nan() {
        return f32::NAN;
    }
    if x == 0.0 {
        return if x.is_sign_negative() { f32::NEG_INFINITY } else { f32::INFINITY };
    }
    if x.is_infinite() {
        return if x < 0.0 { -0.0 } else { 0.0 };
    }
    let (negative, e, f) = parts(x);
    // fraction is 23 bits: 11 index bits, 12 interpolation bits
    from_unit(negative, lerp(&RCP, f), -e)
}

/// `1 / sqrt(|x|)`.
pub fn rsq(x: f32) -> f32 {
    let x = ftz(x).abs();
    if x.is_nan() {
        return f32::NAN;
    }
    if x == 0.0 {
        return f32::INFINITY;
    }
    if x.is_infinite() {
        return 0.0;
    }
    let (_, e, f) = parts(x);
    let k = e >> 1;
    let table: &[u32] = if e & 1 == 0 { &RSQ_EVEN } else { &RSQ_ODD };
    from_unit(false, lerp(table, f), -k)
}

/// `2^x`.
pub fn ex2(x: f32) -> f32 {
    let x = ftz(x);
    if x.is_nan() {
        return f32::NAN;
    }
    if x >= 128.0 {
        return f32::INFINITY;
    }
    if x < -126.0 {
        return 0.0;
    }
    // X = floor(x * 2^23) exactly, from the significand.
    let (negative, e, f) = parts(x);
    let fixed: i64 = if x == 0.0 {
        0
    } else {
        let m = i64::from(f | 1 << 23);
        let s = if negative { -m } else { m };
        if e >= 0 { s << e } else { s >> (-e).min(63) }
    };
    let n = (fixed >> 23) as i32;
    let fraction = (fixed & 0x7f_ffff) as u32;
    let r = lerp(&EX2, fraction); // [2^23, 2^24] = 2^(fraction) * 2^23
    if r >= 1 << 24 {
        compose(false, n + 1, 0)
    } else {
        compose(false, n, (r - (1 << 23)) as u32)
    }
}

/// `log2(|x|)`.
pub fn lg2(x: f32) -> f32 {
    let x = ftz(x).abs();
    if x.is_nan() {
        return f32::NAN;
    }
    if x == 0.0 {
        return f32::NEG_INFINITY;
    }
    if x.is_infinite() {
        return f32::INFINITY;
    }
    let (_, e, f) = parts(x);
    let fixed = i64::from(e) * (1 << 24) + lerp(&LG2, f);
    // i64 -> f32 rounds to nearest even; the scale by 2^-24 is exact.
    fixed as f32 * (1.0 / 16_777_216.0)
}

/// An 8-bit unorm from a float channel: NaN is 0, clamped to [0, 1], then
/// `floor(c * 255 + 0.5)` (spec §11.9).
#[inline]
pub fn unorm8(c: f32) -> u32 {
    floor_i32(add(mul(saturate(c), 255.0), 0.5)) as u32
}

/// binary16 bits to binary32, exactly (subnormals included).
pub fn f16_to_f32(bits: u16) -> f32 {
    let sign = u32::from(bits & 0x8000) << 16;
    let exponent = u32::from((bits >> 10) & 0x1f);
    let fraction = u32::from(bits & 0x3ff);
    if exponent == 0 {
        // 0 or a binary16 subnormal: fraction * 2^-24, exact in binary32.
        let v = fraction as f32 * (1.0 / 16_777_216.0);
        return if sign != 0 { -v } else { v };
    }
    if exponent == 31 {
        return f32::from_bits(sign | 0x7f80_0000 | fraction << 13);
    }
    f32::from_bits(sign | (exponent + 112) << 23 | fraction << 13)
}

/// binary16 bits to binary32 with DAZ16: exponent 0 (zero and subnormal) reads
/// as a zero of the same sign (spec §11.6, §11.12).
pub fn f16_to_f32_daz(bits: u16) -> f32 {
    if bits & 0x7c00 == 0 {
        f32::from_bits(u32::from(bits & 0x8000) << 16)
    } else {
        f16_to_f32(bits)
    }
}

/// binary16 bits to f64 (exact; used by the packed-FP16 reference arithmetic).
pub fn f16_to_f64(bits: u16) -> f64 {
    f64::from(f16_to_f32(bits))
}

/// binary16 bits to f64 with DAZ16 (the packed-FP16 operand read).
pub fn f16_to_f64_daz(bits: u16) -> f64 {
    f64::from(f16_to_f32_daz(bits))
}

/// binary32 to binary16 bits with the FP16 rounding of §11.4: nearest even to
/// 10 significand bits, a signed zero below 2^-14 and a signed infinity above
/// 65504. NaN becomes `0x7e00`.
pub fn f32_to_f16_bits(x: f32) -> u16 {
    if x.is_nan() {
        return 0x7e00;
    }
    let sign = if x.is_sign_negative() { 0x8000 } else { 0 };
    if x.is_infinite() {
        return sign | 0x7c00;
    }
    if x == 0.0 {
        return sign;
    }
    let bits = x.to_bits();
    let mut exponent = ((bits >> 23) & 0xff) as i32 - 127;
    let mut fraction = bits & 0x7f_ffff;
    fraction = fraction.wrapping_add(0x1000 + ((fraction >> 13) & 1));
    if fraction >= 0x80_0000 {
        fraction = 0;
        exponent += 1;
    }
    if exponent < -14 {
        return sign;
    }
    if exponent > 15 {
        return sign | 0x7c00;
    }
    sign | ((exponent + 15) as u16) << 10 | (fraction >> 13) as u16
}

/// f64 to binary16 bits, rounding once (nearest even), with the same range
/// rules as `f32_to_f16_bits`. Used by the packed-FP16 reference arithmetic.
pub fn f64_to_f16_bits(x: f64) -> u16 {
    if x.is_nan() {
        return 0x7e00;
    }
    let sign = if x.is_sign_negative() { 0x8000 } else { 0 };
    if x.is_infinite() {
        return sign | 0x7c00;
    }
    if x == 0.0 {
        return sign;
    }
    let bits = x.to_bits();
    let mut exponent = ((bits >> 52) & 0x7ff) as i32 - 1023;
    let fraction = bits & ((1u64 << 52) - 1);
    if exponent < -14 {
        return sign;
    }
    if exponent > 15 {
        return sign | 0x7c00;
    }
    let mut keep = (fraction >> 42) as u32;
    let low = fraction & ((1u64 << 42) - 1);
    let half = 1u64 << 41;
    if low > half || (low == half && keep & 1 != 0) {
        keep += 1;
    }
    if keep >= 1 << 10 {
        keep = 0;
        exponent += 1;
    }
    if exponent > 15 {
        return sign | 0x7c00;
    }
    sign | ((exponent + 15) as u16) << 10 | keep as u16
}

/// The FP16 precision mode (spec §11.4): round the significand to 10 bits
/// (nearest even), then give a signed zero below 2^-14 (no binary16 denormals)
/// and a signed infinity above 65504. NaN stays NaN. The value stays binary32.
pub fn round_f16(x: f32) -> f32 {
    let x = ftz(x);
    if !x.is_finite() || x == 0.0 {
        return x;
    }
    let bits = x.to_bits();
    let sign = bits & 0x8000_0000;
    let rounded = round_mantissa(bits, 13);
    let exponent = ((rounded >> 23) & 0xff) as i32 - 127;
    if exponent < -14 {
        f32::from_bits(sign)
    } else if exponent > 15 {
        f32::from_bits(sign | 0x7f80_0000)
    } else {
        f32::from_bits(rounded)
    }
}

/// Round the 23-bit significand to `23 - drop` bits, nearest even.
fn round_mantissa(bits: u32, drop: u32) -> u32 {
    let half = 1u32 << (drop - 1);
    let mask = (1u32 << drop) - 1;
    let low = bits & mask;
    let mut base = bits & !mask;
    if low > half || (low == half && (base >> drop) & 1 != 0) {
        base += 1 << drop; // a carry into the exponent is the correct rounding
    }
    base
}

#[cfg(test)]
mod tests {
    use super::*;

    fn ulps(a: f32, b: f32) -> i64 {
        (i64::from(a.to_bits() as i32) - i64::from(b.to_bits() as i32)).abs()
    }

    #[test]
    fn integer_formula_tables_match_their_definition() {
        for i in 0..=2048u64 {
            assert_eq!(u64::from(RCP[i as usize]), ((1u64 << 36) / (2048 + i) + 1) >> 1);
        }
        assert_eq!(RCP[0], 1 << 24);
        assert_eq!(RCP[2048], 1 << 23);
        assert_eq!(RSQ_ODD[2048], 1 << 23);
        assert_eq!(EX2[2048], 1 << 24);
        assert_eq!(LG2[2048], 1 << 24);
        for i in 0..=2048usize {
            let x = 1.0 + i as f64 / 2048.0;
            assert!((f64::from(EX2[i]) - (x - 1.0).exp2() * 8_388_608.0).abs() <= 0.5 + 1e-6);
            assert!((f64::from(LG2[i]) - x.log2() * 16_777_216.0).abs() <= 0.5 + 1e-6);
            assert!((f64::from(RSQ_EVEN[i]) - 16_777_216.0 / x.sqrt()).abs() <= 0.5 + 1e-6);
        }
    }

    #[test]
    fn special_values() {
        assert_eq!(rcp(0.0), f32::INFINITY);
        assert_eq!(rcp(-0.0), f32::NEG_INFINITY);
        assert_eq!(rcp(f32::from_bits(1)), f32::INFINITY); // DAZ
        assert_eq!(rcp(f32::INFINITY).to_bits(), 0);
        assert_eq!(rcp(f32::NEG_INFINITY).to_bits(), 0x8000_0000);
        assert!(rcp(f32::NAN).is_nan());
        assert_eq!(rcp(2.0), 0.5);
        assert_eq!(rcp(-4.0), -0.25);
        assert_eq!(rcp(f32::MAX).to_bits(), 0); // 2^-128 flushes
        assert_eq!(rsq(0.0), f32::INFINITY);
        assert_eq!(rsq(-4.0), 0.5);
        assert_eq!(rsq(f32::INFINITY), 0.0);
        assert_eq!(ex2(0.0), 1.0);
        assert_eq!(ex2(3.0), 8.0);
        assert_eq!(ex2(-1.0), 0.5);
        assert_eq!(ex2(128.0), f32::INFINITY);
        assert_eq!(ex2(-126.0), f32::MIN_POSITIVE);
        assert_eq!(ex2(-126.5), 0.0);
        assert_eq!(ex2(f32::NEG_INFINITY), 0.0);
        assert_eq!(lg2(8.0), 3.0);
        assert_eq!(lg2(-0.25), -2.0);
        assert_eq!(lg2(0.0), f32::NEG_INFINITY);
        assert_eq!(lg2(1.0), 0.0);
    }

    #[test]
    fn accuracy_is_a_few_ulps() {
        let mut worst = [0i64; 4];
        let mut x = 1.0e-30f32;
        while x < 1.0e30 {
            for v in [x, -x] {
                worst[0] = worst[0].max(ulps(rcp(v), (1.0 / f64::from(v)) as f32));
                worst[1] = worst[1].max(ulps(rsq(v), (1.0 / f64::from(v).abs().sqrt()) as f32));
            }
            x *= 1.0137;
        }
        let mut y = -100.0f32;
        while y < 100.0 {
            worst[2] = worst[2].max(ulps(ex2(y), f64::from(y).exp2() as f32));
            y += 0.0371;
        }
        let mut z = 1.0e-20f32;
        while z < 1.0e20 {
            let exact = f64::from(z).log2();
            // absolute error against 2^-24 near 1.0, relative elsewhere
            if exact.abs() > 0.5 {
                worst[3] = worst[3].max(ulps(lg2(z), exact as f32));
            }
            z *= 1.0093;
        }
        assert!(worst[0] <= 2 && worst[1] <= 2, "{worst:?}");
        assert!(worst[2] <= 4 && worst[3] <= 4, "{worst:?}");
    }

    #[test]
    fn mad_is_not_fused_and_denormals_flush() {
        let a = 1.0f32 + 1.0 / 4096.0;
        let fused = a.mul_add(a, -1.0);
        assert_ne!(mad(a, a, -1.0), fused);
        assert_eq!(mad(a, a, -1.0), a * a - 1.0);
        assert_eq!(mul(1.0e-20, 1.0e-20).to_bits(), 0);
        assert_eq!(mul(-1.0e-20, 1.0e-20).to_bits(), 0x8000_0000);
        assert_eq!(add(f32::from_bits(5), 0.0), 0.0);
        assert_eq!(min(f32::NAN, 2.0), 2.0);
        assert_eq!(max(1.0, f32::NAN), 1.0);
        assert_eq!(min(0.0, -0.0).to_bits(), 0);
    }

    #[test]
    fn binary16_decode_and_round_trip() {
        assert_eq!(f16_to_f32(0x3c00), 1.0);
        assert_eq!(f16_to_f32(0xc000), -2.0);
        assert_eq!(f16_to_f32(0x7bff), 65504.0);
        assert_eq!(f16_to_f32(0x0001), 2.0f32.powi(-24)); // subnormal, exact
        assert_eq!(f16_to_f32_daz(0x0001).to_bits(), 0);
        assert_eq!(f16_to_f32_daz(0x8001).to_bits(), 0x8000_0000);
        for bits in 0..=0xffffu32 {
            let bits = bits as u16;
            let value = f16_to_f32(bits);
            if bits & 0x7c00 == 0 {
                // Zero and subnormals: the FP16 rule has no subnormals.
                assert_eq!(f32_to_f16_bits(value), bits & 0x8000, "{bits:04x}");
            } else if bits & 0x7c00 == 0x7c00 && bits & 0x3ff != 0 {
                assert_eq!(f32_to_f16_bits(value), 0x7e00, "{bits:04x}");
            } else {
                assert_eq!(f32_to_f16_bits(value), bits, "{bits:04x}");
            }
        }
        assert_eq!(f64_to_f16_bits(1.0), 0x3c00);
        assert_eq!(f64_to_f16_bits(1.0 + 1.0 / 2048.0), 0x3c00);
        assert_eq!(f64_to_f16_bits(1.0 + 3.0 / 2048.0), 0x3c02);
        assert_eq!(f64_to_f16_bits(65520.0), 0x7c00);
        assert_eq!(f64_to_f16_bits(-1.0e-5), 0x8000);
    }

    #[test]
    fn binary16_rounding() {
        assert_eq!(round_f16(1.0), 1.0);
        assert_eq!(round_f16(1.0 + 1.0 / 2048.0), 1.0); // tie to even
        assert_eq!(round_f16(1.0 + 3.0 / 2048.0), 1.0 + 2.0 / 1024.0);
        assert_eq!(round_f16(65504.0), 65504.0);
        assert_eq!(round_f16(65520.0), f32::INFINITY);
        assert_eq!(round_f16(-1.0e-5).to_bits(), 0x8000_0000); // binary16 denormal
        assert_eq!(round_f16(6.103_515_6e-5), 6.103_515_6e-5); // 2^-14
        assert!(round_f16(f32::NAN).is_nan());
    }
}
