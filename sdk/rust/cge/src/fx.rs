//! 16.16 固定小数点 `Fx`（§6.1）。release では wrap、debug ではオーバーフローで panic。
use core::ops::{Add, AddAssign, Div, Mul, Neg, Sub, SubAssign};

#[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Default, Debug, Hash)]
#[repr(transparent)]
pub struct Fx(pub i32);

impl Fx {
    pub const FRAC_BITS: u32 = 16;
    pub const ZERO: Fx = Fx(0);
    pub const ONE: Fx = Fx(1 << 16);
    pub const HALF: Fx = Fx(1 << 15);
    pub const MAX: Fx = Fx(i32::MAX);
    pub const MIN: Fx = Fx(i32::MIN);

    pub const fn from_raw(raw: i32) -> Fx { Fx(raw) }
    pub const fn raw(self) -> i32 { self.0 }
    pub const fn from_int(v: i32) -> Fx { Fx(v.wrapping_shl(16)) }
    /// 整数部（床関数）。
    pub const fn floor(self) -> i32 { self.0 >> 16 }
    /// 画面座標用: 0 方向へ丸めず、床を取る。
    pub const fn to_pixel(self) -> i32 { self.0 >> 16 }
    pub const fn frac(self) -> Fx { Fx(self.0 & 0xFFFF) }
    pub const fn abs(self) -> Fx { Fx(self.0.wrapping_abs()) }
    pub fn min(self, o: Fx) -> Fx { if self.0 < o.0 { self } else { o } }
    pub fn max(self, o: Fx) -> Fx { if self.0 > o.0 { self } else { o } }
    pub fn clamp(self, lo: Fx, hi: Fx) -> Fx { self.max(lo).min(hi) }
    pub const fn signum(self) -> i32 { self.0.signum() }
    /// 分子/分母 から作る（`const` 向け、分母 != 0）。
    pub const fn ratio(n: i32, d: i32) -> Fx { Fx((((n as i64) << 16) / d as i64) as i32) }

    pub const fn mul(self, o: Fx) -> Fx { Fx((((self.0 as i64) * (o.0 as i64)) >> 16) as i32) }
    /// 0 除算は飽和した値を返す（panic しない）。
    pub const fn div(self, o: Fx) -> Fx {
        if o.0 == 0 {
            return if self.0 >= 0 { Fx::MAX } else { Fx::MIN };
        }
        Fx((((self.0 as i64) << 16) / (o.0 as i64)) as i32)
    }
    pub fn lerp(self, to: Fx, t: Fx) -> Fx { self + (to - self) * t }

    /// 平方根（負は 0）。ビット単位の整数平方根。
    pub fn sqrt(self) -> Fx {
        if self.0 <= 0 { return Fx(0); }
        Fx(isqrt((self.0 as u64) << 16) as i32)
    }
}

/// 整数平方根（床）。
pub fn isqrt(mut n: u64) -> u64 {
    let mut r: u64 = 0;
    let mut bit: u64 = 1 << 62;
    while bit > n { bit >>= 2; }
    while bit != 0 {
        if n >= r + bit {
            n -= r + bit;
            r = (r >> 1) + bit;
        } else {
            r >>= 1;
        }
        bit >>= 2;
    }
    r
}

impl Add for Fx { type Output = Fx; fn add(self, o: Fx) -> Fx { Fx(self.0 + o.0) } }
impl Sub for Fx { type Output = Fx; fn sub(self, o: Fx) -> Fx { Fx(self.0 - o.0) } }
impl Neg for Fx { type Output = Fx; fn neg(self) -> Fx { Fx(-self.0) } }
impl Mul for Fx { type Output = Fx; fn mul(self, o: Fx) -> Fx { Fx::mul(self, o) } }
impl Div for Fx { type Output = Fx; fn div(self, o: Fx) -> Fx { Fx::div(self, o) } }
impl AddAssign for Fx { fn add_assign(&mut self, o: Fx) { *self = *self + o; } }
impl SubAssign for Fx { fn sub_assign(&mut self, o: Fx) { *self = *self - o; } }

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn basics() {
        assert_eq!(Fx::from_int(3) * Fx::from_int(4), Fx::from_int(12));
        assert_eq!(Fx::from_int(1) / Fx::from_int(2), Fx::HALF);
        assert_eq!(Fx::ratio(-3, 2).floor(), -2);
        assert_eq!(Fx::ratio(-3, 2).frac(), Fx::HALF);
        assert_eq!(Fx::ONE.div(Fx::ZERO), Fx::MAX);
        assert_eq!((-Fx::ONE).div(Fx::ZERO), Fx::MIN);
    }

    #[test]
    fn sqrt_matches_float() {
        for raw in [0, 1, 255, 65536, 2 * 65536, 100 * 65536, 0x7FFF_FFFF, 12345678] {
            let got = Fx(raw).sqrt().0 as f64 / 65536.0;
            let want = (raw as f64 / 65536.0).sqrt();
            assert!((got - want).abs() <= 1.0 / 65536.0 + 1e-9, "{raw}: {got} {want}");
        }
        assert_eq!(Fx(-5).sqrt(), Fx::ZERO);
    }
}
