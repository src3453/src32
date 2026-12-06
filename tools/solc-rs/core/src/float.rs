//! A float literal to binary32 bits, rounding as Python does: the decimal to
//! binary64, then that to binary32, both ties-to-even. Integer arithmetic
//! only: `str::parse::<f32>` needs `i128`, which the SRC32 backend lacks.

use alloc::vec;
use alloc::vec::Vec;
use core::cmp::Ordering;

/// Little-endian limbs without leading zeros.
#[derive(Clone)]
struct Big(Vec<u32>);

impl Big {
    fn mul_add(&mut self, factor: u32, add: u32) {
        let mut carry = add as u64;
        for limb in &mut self.0 {
            let value = *limb as u64 * factor as u64 + carry;
            *limb = value as u32;
            carry = value >> 32;
        }
        if carry != 0 {
            self.0.push(carry as u32);
        }
    }

    fn bits(&self) -> i32 {
        match self.0.last() {
            Some(top) => self.0.len() as i32 * 32 - top.leading_zeros() as i32,
            None => 0,
        }
    }

    fn shl(&mut self, count: i32) {
        for _ in 0..count {
            self.mul_add(2, 0);
        }
    }

    fn compare(&self, other: &Big) -> Ordering {
        self.0
            .len()
            .cmp(&other.0.len())
            .then_with(|| self.0.iter().rev().cmp(other.0.iter().rev()))
    }

    /// `self -= other`, which is not larger.
    fn subtract(&mut self, other: &Big) {
        let mut borrow = false;
        for (i, limb) in self.0.iter_mut().enumerate() {
            let (a, x) = limb.overflowing_sub(other.0.get(i).copied().unwrap_or(0));
            let (b, y) = a.overflowing_sub(borrow as u32);
            *limb = b;
            borrow = x || y;
        }
        while self.0.last() == Some(&0) {
            self.0.pop();
        }
    }
}

/// `value / 2^drop`, ties to even; `sticky` marks nonzero bits already lost.
fn round(value: u64, drop: i32, sticky: bool) -> u64 {
    if drop >= 64 {
        return 0;
    }
    let kept = value >> drop;
    let rest = value & ((1 << drop) - 1);
    let half = 1u64 << (drop - 1);
    let up = rest > half || (rest == half && (sticky || kept & 1 != 0));
    kept + up as u64
}

/// The bits of `text` (a float literal without its `f` suffix); `None` if it
/// is not finite in binary32.
pub fn parse_f32(text: &str) -> Option<u32> {
    let (sign, text) = match text.strip_prefix('-') {
        Some(rest) => (0x8000_0000u32, rest),
        None => (0, text),
    };
    let (mantissa, exponent) = match text.split_once(['e', 'E']) {
        Some((m, e)) => (m, e),
        None => (text, "0"),
    };
    let (negative, digits) = match exponent.strip_prefix('-') {
        Some(d) => (true, d),
        None => (false, exponent.strip_prefix('+').unwrap_or(exponent)),
    };
    let mut scale = 0i32;
    for c in digits.chars() {
        scale = (scale * 10 + c.to_digit(10)? as i32).min(1_000_000);
    }
    if negative {
        scale = -scale;
    }

    let mut number = Big(Vec::new());
    let (mut length, mut fraction) = (0i32, false);
    for c in mantissa.chars() {
        if c == '.' {
            fraction = true;
            continue;
        }
        let digit = c.to_digit(10)?; // rejects "inf" and "nan"
        number.mul_add(10, digit);
        if !number.0.is_empty() {
            length += 1;
        }
        if fraction {
            scale -= 1;
        }
    }
    if number.0.is_empty() || length + scale < -50 {
        return Some(sign);
    }
    if length + scale > 40 {
        return None;
    }

    let mut divisor = Big(vec![1]);
    for _ in 0..scale.max(0) {
        number.mul_add(10, 0);
    }
    for _ in 0..(-scale).max(0) {
        divisor.mul_add(10, 0);
    }
    // quotient = number * 2^shift / divisor, in [2^54, 2^55).
    let mut shift = 54 - (number.bits() - divisor.bits());
    number.shl(shift.max(0));
    divisor.shl((-shift).max(0));
    let mut low = divisor.clone();
    low.shl(54);
    if number.compare(&low) == Ordering::Less {
        number.shl(1);
        shift += 1;
    }
    let mut quotient = 0u64;
    for bit in (0..55).rev() {
        let mut part = divisor.clone();
        part.shl(bit);
        if number.compare(&part) != Ordering::Less {
            number.subtract(&part);
            quotient |= 1 << bit;
        }
    }

    // binary64: value = double * 2^exponent.
    let mut double = round(quotient, 2, !number.0.is_empty());
    let mut exponent = 2 - shift;
    if double == 1 << 53 {
        double >>= 1;
        exponent += 1;
    }
    // binary32.
    let mut leading = exponent + 52;
    if leading < -126 {
        // Subnormal; rounding up to 2^23 gives the smallest normal.
        return Some(sign | round(double, 29 + (-126 - leading), false) as u32);
    }
    let mut single = round(double, 29, false);
    if single == 1 << 24 {
        single >>= 1;
        leading += 1;
    }
    if leading > 127 {
        return None;
    }
    Some(sign | ((leading + 127) as u32) << 23 | (single as u32 & 0x007F_FFFF))
}
