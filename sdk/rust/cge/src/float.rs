//! VPU 用 binary32（§6.3）。整数演算だけで `Fx` をビット列にする。SoftFloat を呼ばない。
use crate::Fx;

/// `Fx` を IEEE 754 binary32 のビット列へ（最近接偶数丸め）。
pub fn fx_to_f32_bits(v: Fx) -> u32 {
    if v.0 == 0 { return 0; }
    let sign = (v.0 as u32) & 0x8000_0000;
    let mag = v.0.unsigned_abs();
    let msb = 31 - mag.leading_zeros();
    let mut exp = msb + 127 - 16;
    let mant: u32;
    if msb <= 23 {
        mant = (mag << (23 - msb)) & 0x7F_FFFF;
    } else {
        let sh = msb - 23;
        let mut m = mag >> sh;
        let rem = mag & ((1 << sh) - 1);
        let half = 1u32 << (sh - 1);
        if rem > half || (rem == half && (m & 1) == 1) { m += 1; }
        if m == 1 << 24 { m >>= 1; exp += 1; }
        mant = m & 0x7F_FFFF;
    }
    sign | (exp << 23) | mant
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn matches_hardware_cast() {
        let mut vals = alloc::vec![0, 1, -1, 65536, -65536, 0x7FFF_FFFF, i32::MIN, 0x0100_0001, 0x0100_0003, 0x00FF_FFFF, 0x01FF_FFFF, 0x7FFF_FF80];
        let mut s: u32 = 12345;
        for _ in 0..200_000 {
            s = s.wrapping_mul(1664525).wrapping_add(1013904223);
            vals.push((s as i32) >> ((s >> 27) & 31));
        }
        for raw in vals {
            let want = (raw as f64 / 65536.0) as f32; // 2 のべき乗で割るので正確
            assert_eq!(fx_to_f32_bits(Fx(raw)), want.to_bits(), "raw {raw}");
        }
    }
}
