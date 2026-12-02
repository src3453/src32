//! 角度（`u16`、65536 = 1 周）と三角関数（§6.2）。
use crate::{Fx, tables::{ATAN_TURN, SIN_QUARTER}};

pub type Angle = u16;

fn sin_at(i: u32) -> i32 {
    let i = i & 1023;
    let j = (i & 255) as usize;
    match i >> 8 {
        0 => SIN_QUARTER[j],
        1 => SIN_QUARTER[256 - j],
        2 => -SIN_QUARTER[j],
        _ => -SIN_QUARTER[256 - j],
    }
}

pub fn sin(a: Angle) -> Fx {
    let i = (a >> 6) as u32;
    let f = (a & 63) as i32;
    let (s0, s1) = (sin_at(i), sin_at(i + 1));
    Fx(s0 + (((s1 - s0) * f) >> 6))
}

pub fn cos(a: Angle) -> Fx { sin(a.wrapping_add(16384)) }

/// CORDIC（ベクトルモード）。(0,0) は 0。
pub fn atan2(y: Fx, x: Fx) -> Angle {
    if x.0 == 0 && y.0 == 0 { return 0; }
    let (mut x, mut y) = (x.0 as i64, y.0 as i64);
    let mut z: i32 = 0;
    if x < 0 {
        x = -x;
        y = -y;
        z = 32768;
    }
    for (k, a) in ATAN_TURN.iter().enumerate() {
        let (dx, dy) = (y >> k, x >> k);
        if y > 0 {
            x += dx;
            y -= dy;
            z += a;
        } else {
            x -= dx;
            y += dy;
            z -= a;
        }
    }
    z as u16
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn sin_cos_accuracy() {
        let mut worst = 0.0f64;
        for a in 0..=65535u32 {
            let t = a as f64 / 65536.0 * core::f64::consts::TAU;
            worst = worst.max((sin(a as u16).0 as f64 / 65536.0 - t.sin()).abs());
            worst = worst.max((cos(a as u16).0 as f64 / 65536.0 - t.cos()).abs());
        }
        assert!(worst < 3e-5 /* 約 2 LSB: 表の丸め 0.5 + 補間の切り捨て 1 + 補間誤差 */, "worst {worst}");
        assert_eq!(sin(0), Fx::ZERO);
        assert_eq!(sin(16384), Fx::ONE);
        assert_eq!(cos(32768), -Fx::ONE);
    }

    #[test]
    fn atan2_accuracy() {
        for (y, x) in [(1.0, 1.0), (1.0, -1.0), (-1.0, -1.0), (-1.0, 1.0), (0.0, 1.0), (0.0, -1.0), (3.0, 0.5), (-0.01, 7.0)] {
            let got = atan2(Fx((y * 65536.0) as i32), Fx((x * 65536.0) as i32)) as i32;
            let want = ((f64::atan2(y, x) / core::f64::consts::TAU * 65536.0).round() as i64).rem_euclid(65536) as i32;
            let d = (got - want).rem_euclid(65536);
            assert!(d.min(65536 - d) <= 3, "{y},{x}: {got} {want}");
        }
        assert_eq!(atan2(Fx::ZERO, Fx::ZERO), 0);
    }
}
